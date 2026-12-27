// Runs Clife patterns with engine.h, on an NVIDIA GPU (built with nvcc) or on CPU threads (built with g++).
// See README.md in this folder.
#include "engine.h"
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>
#include <unordered_map>
#include <vector>

[[noreturn]] static void fail(const std::string &m) { fprintf(stderr, "%s\n", m.c_str()); exit(1); }
static double now() { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); }

// ---- the device ----
#ifdef __CUDACC__
static void ok(cudaError_t e, const char *what) { if (e != cudaSuccess) fail(std::string(what) + ": " + cudaGetErrorString(e)); }
template <class V> V *take(size_t n) { V *p; ok(cudaMalloc(&p, n * sizeof(V)), "allocating GPU memory"); ok(cudaMemset(p, 0, n * sizeof(V)), "clearing GPU memory"); return p; }
template <class V> void wipe(V *p, size_t n) { ok(cudaMemset(p, 0, n * sizeof(V)), "clearing GPU memory"); }
template <class V> void to_device(V *d, const V *h, size_t n) { ok(cudaMemcpy(d, h, n * sizeof(V), cudaMemcpyHostToDevice), "copying to the GPU"); }
template <class V> void to_host(V *h, const V *d, size_t n) { ok(cudaMemcpy(h, d, n * sizeof(V), cudaMemcpyDeviceToHost), "copying from the GPU"); }
__global__ void kernel(const __grid_constant__ Params P) {
    __shared__ Shared S;
    Block B;
    block_main(P, S, B, blockIdx.x, threadIdx.x);
}
static void launch(const Params &P) { kernel<<<P.blocks, NT>>>(P); ok(cudaDeviceSynchronize(), "running on the GPU"); }
static size_t device(u32 &blocks, u64 &ticks_per_ms) {
    cudaDeviceProp p;
    int n = 0;
    ok(cudaGetDeviceCount(&n), "looking for a GPU");
    ok(cudaGetDeviceProperties(&p, 0), "looking at the GPU");
    size_t avail, total;
    ok(cudaMemGetInfo(&avail, &total), "looking at the GPU memory");
    int khz;
    ok(cudaDeviceGetAttribute(&khz, cudaDevAttrClockRate, 0), "looking at the GPU");
    ticks_per_ms = khz;
    // All blocks must be resident at once, because they wait for each other: one per multiprocessor is always safe.
    if (!blocks) blocks = p.multiProcessorCount;
    if (blocks > (u32)p.multiProcessorCount) fail("--blocks can be at most " + std::to_string(p.multiProcessorCount) + " on this GPU");
    printf("%s, %d multiprocessors, %.1f of %.1f GB free\n", p.name, p.multiProcessorCount, avail / 1e9, total / 1e9);
    return avail * 85 / 100;
}
#else
template <class V> V *take(size_t n) { V *p = (V *)calloc(n, sizeof(V)); if (!p) fail("not enough memory"); return p; }
template <class V> void wipe(V *p, size_t n) { memset((void *)p, 0, n * sizeof(V)); }
template <class V> void to_device(V *d, const V *h, size_t n) { memcpy((void *)d, h, n * sizeof(V)); }
template <class V> void to_host(V *h, const V *d, size_t n) { memcpy((void *)h, d, n * sizeof(V)); }
static void launch(const Params &P) {
    std::vector<std::thread> t;
    std::vector<Shared> S(P.blocks);
    std::vector<Block> B(P.blocks);
    for (u32 b = 0; b < P.blocks; b++)
        for (u32 i = 0; i < NT; i++) t.emplace_back([&, b, i] { block_main(P, S[b], B[b], b, i); });
    for (auto &x : t) x.join();
}
static size_t device(u32 &blocks, u64 &ticks_per_ms) {
    ticks_per_ms = 1000000;
    if (!blocks) blocks = 1;
    printf("CPU threads: %u blocks of %u\n", blocks, (u32)NT);
    return 1ull << 30;
}
#endif

// ---- the engine, seen from the host ----
struct Engine {
    Params P{};
    State G{};
    u64 tick;
    u32 collections = 0, launches = 0;

    Engine(size_t mem, u32 blocks, u32 wide, u32 wide_leaf, u32 ms) {
        size_t most = device(blocks, tick);
        if (!mem) mem = most;
        P.blocks = blocks; P.wide = wide; P.wide_leaf = wide_leaf; P.budget = ms * tick;
        P.cap_arena = std::min<size_t>(mem / 32 / 4, 32u << 20);
        P.cap_leaves = std::clamp<size_t>(mem / 12 / sizeof(Leaf), 1 << 14, 1 << 22);
        size_t left = mem - P.cap_arena * 4ull - P.cap_leaves * sizeof(Leaf), heads = 1 << 16;
        while (heads * 2 * 4 <= left / 9) heads *= 2;
        P.cap_nodes = std::min<size_t>((left - heads * 4) / sizeof(Node), 1u << 30);
        P.mask_heads = heads - 1;
        size_t lh = 1 << 14;
        while (lh < P.cap_leaves) lh *= 2;
        P.mask_leaf_heads = lh - 1;
        P.nodes = take<Node>(P.cap_nodes); P.heads = take<u32>(heads);
        P.leaves = take<Leaf>(P.cap_leaves); P.leaf_heads = take<u32>(lh);
        P.arena = take<u32>(P.cap_arena); P.spare = take<u32>(2 * blocks * NT); P.st = take<State>(1);
        G.cursor = BIAS;
        P.clock = 1;
        printf("Room for %.1f million nodes and %u different blocks of cells\n", P.cap_nodes / 1e6, P.cap_leaves);
    }

    /// Writes nodes 1.. to the device and builds the hash table for them.
    void store(std::vector<Node> &N) {
        std::vector<u32> heads(P.mask_heads + 1ull);
        for (u32 i = 1; i < N.size(); i++) {
            u32 &h = heads[node_hash(N[i].c) & P.mask_heads];
            N[i].next = h;
            h = i;
        }
        to_device(P.nodes, N.data(), N.size());
        to_device(P.heads, heads.data(), heads.size());
        wipe(P.spare, 2 * P.blocks * NT);
        G.n.nodes = N.size();
    }
    void store_leaves(std::vector<Leaf> &L) {
        std::vector<u32> heads(P.mask_leaf_heads + 1ull);
        for (u32 i = 1; i < L.size(); i++) {
            u32 a = 0, b = 0; // as in leaf()
            for (u32 j = 0; j < LEAF_WORDS; j++) {
                u32 h = mix(L[i].d[j] + j * 0x9e3779b9u + 1);
                a += h;
                b += mix(h ^ 0x5bd1e995u);
            }
            L[i].hash = (u64)a << 32 | b;
            u32 &h = heads[mix(a) & P.mask_leaf_heads];
            L[i].next = h;
            h = i;
        }
        to_device(P.leaves, L.data(), L.size());
        to_device(P.leaf_heads, heads.data(), heads.size());
        G.n.leaves = L.size();
    }

    /// Frees nodes: keeps the field and the results used last, up to about `keep` of the table.
    void collect(double keep) {
        collections++;
        u32 n = std::min(G.n.nodes, P.cap_nodes);
        std::vector<Node> N(n);
        to_host(N.data(), P.nodes, n);
        std::map<u32, size_t, std::greater<u32>> ages;
        for (u32 i = 1; i < n; i++) ages[N[i].tag >> 8]++;
        size_t sum = 0;
        u32 oldest = ~0u;
        for (auto [age, count] : ages) {
            if ((sum += count) > keep * P.cap_nodes) break;
            oldest = age;
        }
        std::vector<u32> to(n), todo;
        auto mark = [&](u32 r) {
            todo.push_back(r);
            while (!todo.empty()) {
                u32 x = todo.back();
                todo.pop_back();
                if (x & LEAF || to[x]) continue;
                to[x] = 1;
                todo.insert(todo.end(), N[x].c, N[x].c + 4);
            }
        };
        auto has = [](const Node &q) { return (q.tag & 255) && (q.tag & 255) != BUSY; };
        for (u32 i = 1; i <= TOP; i++) mark(i);
        mark(G.root);
        for (u32 i = TOP + 1; i < n; i++)
            if (N[i].tag >> 8 >= oldest && N[i].c[0]) {
                mark(i);
                if (has(N[i])) mark(N[i].res);
            }
        u32 made = 1;
        for (u32 i = 1; i < n; i++) if (to[i]) to[i] = made++;
        auto at = [&](u32 x) { return x & LEAF ? x : to[x]; };
        std::vector<Node> out(made);
        for (u32 i = 1; i < n; i++) {
            if (!to[i]) continue;
            Node q = N[i];
            for (u32 &c : q.c) c = at(c);
            q.res = has(q) ? at(q.res) : 0;
            if (!q.res) q.tag &= ~255u;
            out[to[i]] = q;
        }
        G.root = to[G.root];
        store(out);
    }

    /// 30 * 2^k generations.
    void step(u32 k) {
        P.k = k;
        for (double keep : {0.4, 0., -1.}) {
            u32 root = G.root, level = G.level;
            if (P.clock >= 0xfffff0) { collect(0); P.clock = 1; }
            if (G.n.nodes + 1024 > P.cap_nodes) { collect(keep); root = G.root; }
            P.begin = 1;
            do {
                P.clock++;
                to_device(P.st, &G, 1);
                launch(P);
                to_host(&G, P.st, 1);
                launches++;
                P.begin = 0;
            } while (G.status == RUNNING);
            if (G.status == DONE) return;
            if (G.status == LEAVES_FULL) fail("Too many different blocks of cells: this pattern does not fit the 75 x 75 grid, or give it more --memory.");
            G.root = root; G.level = level;
            if (G.status == ARENA_FULL) fail("A phase was too wide for its lists. More --memory or a smaller step helps.");
            if (keep < 0) break;
            collect(keep);
        }
        fail("Out of memory at this step size. Use more --memory or a smaller -k.");
    }
};

// ---- patterns ----
struct Screen { double x, y, dx, dy; int cols, rows; double size, full; bool there = false; };
typedef std::array<u32, LEAF_WORDS> Cells;
struct CellsHash { size_t operator()(const Cells &c) const { u64 h = 0; for (u32 w : c) h = (h ^ w) * 0x9E3779B97F4A7C15ull, h ^= h >> 29; return h; } };

static void load(const char *file, Engine &E, Screen &screen) {
    FILE *f = fopen(file, "rb");
    if (!f) fail(std::string("Cannot open ") + file);
    struct Quad { u32 l; u32 c[4]; u64 cells; };
    std::vector<Quad> q(1);
    std::string line;
    auto read = [&] { line.clear(); int c; while ((c = getc(f)) != EOF && c != '\n') if (c != '\r') line += (char)c; return c != EOF || !line.empty(); };
    if (!read() || line.compare(0, 4, "[M2]")) fail("Only macrocell (.mc) files are supported. For .mc.gz, unpack it first.");
    while (read()) {
        if (line.empty()) continue;
        if (line[0] == '#') {
            if (!line.compare(0, 2, "#R") && line.find("B3/S23") == std::string::npos) fail("Only B3/S23 is supported.");
            Screen s;
            if (sscanf(line.c_str(), "#C screen %lf %lf %lf %lf %d %d %lf %lf", &s.x, &s.y, &s.dx, &s.dy, &s.cols, &s.rows, &s.size, &s.full) == 8) { s.there = true; screen = s; }
        } else if (strchr(".*$", line[0])) {
            Quad n{3, {}, 0};
            u32 x = 0, y = 0;
            for (char c : line) {
                if (c == '$') { y++; x = 0; continue; }
                if (x > 7 || y > 7) fail("The file is damaged.");
                if (c == '*') n.cells |= 1ull << (y * 8 + x);
                x++;
            }
            q.push_back(n);
        } else {
            Quad n{};
            if (sscanf(line.c_str(), "%u %u %u %u %u", &n.l, &n.c[0], &n.c[1], &n.c[2], &n.c[3]) != 5 || n.l < 4 || n.l > 40) fail("The file is damaged.");
            for (u32 c : n.c) if (c >= q.size() || (c && q[c].l != n.l - 1)) fail("The file is damaged.");
            q.push_back(n);
        }
    }
    fclose(f);
    if (q.size() < 2) fail("The pattern is empty.");
    u32 root = q.size() - 1;
    // Level so that 75 * 2^(level-1) covers half the field.
    u32 level = 2;
    while ((75ll << level) < (1ll << q[root].l)) level++;
    long long corner = (75ll << (level - 1)) - (1ll << (q[root].l - 1));
    // Spread the 8 x 8 squares over the blocks they touch.
    std::unordered_map<u64, u32> where;
    std::vector<Cells> blocks;
    u64 last = ~0ull; u32 last_i = 0;
    auto set = [&](long long x, long long y, u32 bits) { // up to 8 cells of a row, all in one block
        u64 key = (u64)(y / 75) << 32 | (u64)(x / 75);
        if (key != last) {
            auto [it, fresh] = where.try_emplace(key, blocks.size());
            if (fresh) blocks.push_back(Cells{});
            last = key; last_i = it->second;
        }
        u32 *r = &blocks[last_i][y % 75 * 3], s = x % 75;
        u64 v = (u64)bits << (s & 31);
        r[s >> 5] |= (u32)v;
        if (v >> 32) r[(s >> 5) + 1] |= v >> 32;
    };
    auto walk = [&](auto &self, u32 n, long long x, long long y) -> void {
        if (!n) return;
        const Quad &a = q[n];
        if (a.l > 3) {
            long long h = 1ll << (a.l - 1);
            for (int i = 0; i < 4; i++) self(self, a.c[i], x + (i & 1) * h, y + (i >> 1) * h);
            return;
        }
        for (int j = 0; j < 8; j++) {
            u32 row = a.cells >> (8 * j) & 255, fit = std::min<u32>(8, 75 - x % 75);
            if (row & ((1u << fit) - 1)) set(x, y + j, row & ((1u << fit) - 1));
            if (row >> fit) set(x + fit, y + j, row >> fit);
        }
    };
    walk(walk, root, corner, corner);
    // Leaf 1 and nodes 1..TOP are empty.
    std::vector<Leaf> L(2);
    std::vector<Node> N(TOP + 1);
    memset((void *)L.data(), 0, 2 * sizeof(Leaf));
    memset((void *)N.data(), 0, N.size() * sizeof(Node));
    for (u32 l = 1; l <= TOP; l++) for (u32 &c : N[l].c) c = l == 1 ? EMPTY_LEAF : l - 1;
    std::unordered_map<Cells, u32, CellsHash> kinds;
    std::map<u64, u32> here;
    for (auto [key, i] : where) {
        auto [it, fresh] = kinds.try_emplace(blocks[i], (u32)L.size());
        if (fresh) {
            if (L.size() + 1 >= E.P.cap_leaves) fail("This pattern does not repeat on the 75 x 75 grid. Only Clife circuits are supported.");
            Leaf x{};
            std::copy(blocks[i].begin(), blocks[i].end(), x.d);
            L.push_back(x);
        }
        here[key] = it->second | LEAF;
    }
    printf("%s: %zu blocks in use, %zu different\n", file, where.size(), kinds.size());
    for (u32 l = 1; l <= level; l++) {
        std::map<u64, std::array<u32, 4>> up;
        for (auto [key, n] : here) {
            u64 x = (u32)key, y = key >> 32;
            u32 e = l == 1 ? EMPTY_LEAF : l - 1;
            up.try_emplace((y >> 1) << 32 | x >> 1, std::array<u32, 4>{e, e, e, e}).first->second[(y & 1) * 2 + (x & 1)] = n;
        }
        std::map<std::array<u32, 4>, u32> seen;
        here.clear();
        for (auto &[key, c] : up) {
            auto [it, fresh] = seen.try_emplace(c, (u32)N.size());
            if (fresh) { Node n{}; std::copy(c.begin(), c.end(), n.c); n.tag = 1 << 8; N.push_back(n); }
            here[key] = it->second;
        }
    }
    if (N.size() + 1024 > E.P.cap_nodes) fail("Not enough --memory for this pattern.");
    E.G.root = here.begin()->second;
    E.G.level = level;
    E.store_leaves(L);
    E.store(N);
}

/// A copy of the field, to look at.
struct View {
    std::vector<Node> N; std::vector<Leaf> L; u32 root, level;
    std::unordered_map<u32, u64> pops, sums;
    View(const Engine &E) : N(E.G.n.nodes), L(E.G.n.leaves), root(E.G.root), level(E.G.level) {
        to_host(N.data(), E.P.nodes, N.size());
        to_host(L.data(), E.P.leaves, L.size());
    }
    static bool empty(u32 n) { return n <= TOP || n == EMPTY_LEAF; }
    u64 pop(u32 n) {
        if (empty(n)) return 0;
        auto it = pops.find(n);
        if (it != pops.end()) return it->second;
        u64 p = 0;
        if (n & LEAF) for (u32 w : L[n & ~LEAF].d) p += __builtin_popcount(w);
        else for (u32 c : N[n].c) p += pop(c);
        return pops[n] = p;
    }
    /// A number that depends only on the cells, not on how the nodes happen to be numbered.
    u64 sum(u32 n) {
        if (empty(n)) return 0;
        auto it = sums.find(n);
        if (it != sums.end()) return it->second;
        u64 h = n & LEAF ? 1 : 2;
        auto put = [&](u64 v) { h = (h ^ v) * 0xD6E8FEB86659FD93ull; h ^= h >> 32; };
        if (n & LEAF) for (u32 w : L[n & ~LEAF].d) put(w);
        else for (u32 c : N[n].c) put(sum(c));
        return sums[n] = h;
    }
    /// The same for the whole field, whatever empty border it has.
    u64 checksum() {
        u32 n = root, l = level;
        while (l > 2) {
            u32 k[4];
            for (u32 i = 0; i < 4; i++) {
                u32 c = N[n].c[i];
                for (u32 j = 0; j < 4; j++) if (j != 3 - i && !empty(N[c].c[j])) goto out;
                k[i] = N[c].c[3 - i];
            }
            Node m{};
            std::copy(k, k + 4, m.c);
            N.push_back(m);
            n = N.size() - 1;
            l--;
        }
    out:
        return sum(n);
    }
    u64 in(u32 n, u32 l, const double *r) {
        double s = 75. * std::exp2(l);
        if (empty(n) || r[0] >= s || r[1] >= s || r[2] <= 0 || r[3] <= 0) return 0;
        if (r[0] <= 0 && r[1] <= 0 && r[2] >= s && r[3] >= s) return pop(n);
        u64 p = 0;
        if (!l) {
            for (int y = std::max(0., r[1]); y < std::min(75., r[3]); y++)
                for (int x = std::max(0., r[0]); x < std::min(75., r[2]); x++) p += L[n & ~LEAF].d[y * 3 + x / 32] >> (x & 31) & 1;
            return p;
        }
        for (int i = 0; i < 4; i++) {
            double dx = (i & 1) * s / 2, dy = (i >> 1) * s / 2, k[4] = {r[0] - dx, r[1] - dy, r[2] - dx, r[3] - dy};
            p += in(N[n].c[i], l - 1, k);
        }
        return p;
    }
    void draw(const Screen &s) {
        double h = 75. * std::exp2(level - 1);
        for (int j = 0; j < s.rows; j++) {
            for (int i = 0; i < s.cols; i++) {
                double x = s.x + i * s.dx + h, y = s.y + j * s.dy + h, r[4] = {x, y, x + s.size, y + s.size};
                int v = std::min(9., in(root, level, r) / s.full * 9.99);
                printf("%c%c", " .:-=+*#%@"[v], " .:-=+*#%@"[v]);
            }
            puts("");
        }
    }
};

int main(int argc, char **argv) {
    const char *usage = "Usage: clife_gpu PATTERN.mc [--every GENERATIONS] [--pictures N] [-k K] [--memory MB] [--screen] [--check]\n"
                        "                 [--blocks N] [--wide ITEMS] [--wide-leaf ITEMS] [--slice MS]\n"
                        "  --every      generations per picture, a multiple of 30 (default 19660800, one picture of Tetris)\n"
                        "  -k           largest step: 30 * 2^K generations (default: the largest that fits --every)\n"
                        "  --screen     draw the pattern's own screen as text after each picture\n"
                        "  --check      print the number of live cells and a checksum of the field after each picture\n"
                        "  --blocks     GPU blocks (default: one per multiprocessor); 1 never shares work\n"
                        "  --wide       phases with at least this many items are shared by all blocks (--wide-leaf: for cells)\n"
                        "  --slice      milliseconds until the kernel comes back to the host (default 200)";
    const char *file = nullptr;
    u64 every = 19660800, pictures = 3, mem = 0, k = 99, blocks = 0, wide = 4 * NT, wide_leaf = 3, slice = 200;
    bool screen = false, check = false;
    for (int i = 1; i < argc; i++) {
        std::string a = argv[i];
        auto num = [&] { if (++i >= argc) fail(usage); char *e; u64 v = strtoull(argv[i], &e, 10); if (*e || !*argv[i]) fail(usage); return v; };
        if (a == "--every") every = num();
        else if (a == "--pictures") pictures = num();
        else if (a == "-k") k = num();
        else if (a == "--memory") mem = num() << 20;
        else if (a == "--blocks") blocks = num();
        else if (a == "--wide") wide = std::max<u64>(1, num());
        else if (a == "--wide-leaf") wide_leaf = std::max<u64>(1, num());
        else if (a == "--slice") slice = std::max<u64>(1, num());
        else if (a == "--screen") screen = true;
        else if (a == "--check") check = true;
        else if (a[0] == '-' || file) fail(usage);
        else file = argv[i];
    }
    if (!file) fail(usage);
    if (!every || every % 30) fail("--every must be a multiple of 30.");
    if (mem && mem < 96u << 20) fail("--memory must be at least 96 (MB).");
    k = std::min<u64>(k, __builtin_ctzll(every / 30));
    if (k < 1) fail("The smallest step here is 60 generations.");
    if (k > 40) fail("This step is too large.");

    Engine E(mem, blocks, wide, wide_leaf, slice);
    Screen s;
    load(file, E, s);
    if (screen && !s.there) fail("This pattern has no #C screen comment.");
    auto show = [&](u64 g) {
        if (!screen && !check) return;
        View v(E);
        if (check) printf("CHECK gen %llu cells %llu sum %016llx\n", (unsigned long long)g, (unsigned long long)v.pop(v.root), (unsigned long long)v.checksum());
        if (screen) v.draw(s);
    };
    show(0);
    printf("Steps of %llu generations\n", 30ull << k);
    for (u64 p = 1; p <= pictures; p++) {
        State a = E.G;
        u32 c = E.collections, l = E.launches;
        double t = now();
        for (u64 i = 0; i < every / (30ull << k); i++) E.step(k);
        t = now() - t;
        const State &b = E.G;
        printf("picture %llu: %.3f s | %llu phases, %llu results (%llu blocks run), %llu loops shared | %u launches, %u clean-ups, %.1f%% full\n", (unsigned long long)p, t,
               (unsigned long long)(b.phases - a.phases), (unsigned long long)(b.work - a.work), (unsigned long long)(b.leaf_runs - a.leaf_runs), (unsigned long long)(b.wide - a.wide),
               E.launches - l, E.collections - c, 100. * b.n.nodes / E.P.cap_nodes);
        show(p * every);
        fflush(stdout);
    }
}
