// The GPU half of the tile HashLife in viewer/source/src/tiles.rs: same 75 x 75 blocks, same nodes, same results.
//
// The recursion is walked breadth-first: all unknown nodes of one level form a batch ("frame"). A frame needs its
// children twice, the second time only after the first is complete, so a step of 30 * 2^k generations is a chain of
// up to 2^(k+1) phases that cannot overlap. Most of them hold only tens of nodes. Launching a kernel for each would
// cost far more than the work, so ONE kernel runs the whole recursion with the frames in shared memory:
//
//   - block 0 leads. It does small phases alone; its threads meet at a cheap block barrier.
//   - a phase with many items is published as a job, and all blocks take chunks of it.
//   - after a time limit the kernel saves its frames and returns; the host launches it again. That keeps
//     drivers that stop long kernels (Windows, or a GPU that also drives the screen) happy.
//
// Every thread of a block runs the same control code; `tid` picks its share of a loop. The same source compiles as
// CUDA and as ordinary C++ threads, so the barriers and atomics can be tested without a GPU.
#pragma once
#include <cstdint>
typedef uint32_t u32;
typedef uint64_t u64;

#ifdef __CUDACC__
#define FN __device__ __forceinline__
#define BIGFN __device__ __noinline__
#define BOTH __host__ __device__ __forceinline__
#else
#define FN inline
#define BIGFN inline
#define BOTH inline
#include <barrier>
#include <chrono>
#include <thread>
#endif

#ifndef NT
#define NT 256 // threads per block
#endif

const u32 S75 = 75, STEP = 30;
const u32 LEAF = 1u << 31, EMPTY_LEAF = LEAF | 1, TOP = 60; // node number l (1..TOP) is the empty node of level l
const u32 ANY = 255, BUSY = 254;                            // low byte of a tag, else a step size; 0: no result
const u32 LEAF_WORDS = 225, FIELD_WORDS = 750;              // 75 rows x 3 words; 150 rows x 5 words
const u32 MAXF = 64;

struct Node { u32 c[4], next, res, res2, tag; };
struct Leaf { u32 d[LEAF_WORDS], next; u64 hash; };
static_assert(sizeof(Node) == 32 && sizeof(Leaf) == 912, "layout");

struct Frame { u32 base, n, l, stage; }; // arena: base: n todo, 9n first halves, 4n second halves, then the child's frame
struct Counts { u32 nodes, leaves, todo; };
enum Status : u32 { RUNNING, DONE, NODES_FULL, LEAVES_FULL, ARENA_FULL };
enum Op : u32 { OP_LEAF, OP_NINE, OP_FOUR, OP_JOIN, OP_QUIT };

/// Everything that outlives one launch, except the tables.
struct State {
    Frame f[MAXF];
    u32 sp; // number of frames
    Counts n;
    u32 root, level, low, status;
    // The job for all blocks. High half of `cursor`: job number. Low half: chunks left + BIAS.
    u64 cursor;
    u32 op, l, base, items, done, live;
    // Statistics.
    u64 phases, work, wide, leaf_runs;
};
struct Params {
    Node *nodes; u32 *heads; Leaf *leaves; u32 *leaf_heads; u32 *arena; u32 *spare; State *st;
    u32 cap_nodes, mask_heads, cap_leaves, mask_leaf_heads, cap_arena;
    u32 k, clock, begin, blocks, wide, wide_leaf;
    u64 budget; // clock ticks per launch
};
const u64 BIAS = 1u << 30;

/// What the threads of one block share.
struct Shared {
    Frame f[MAXF];
    u32 sp;
    Counts n;
    u32 b[4]; u64 b64;
    u32 eq, h1, h2;
    u32 field[2][FIELD_WORDS];
    u32 cut[LEAF_WORDS];
};

// ---- atomics and barriers ----
#ifdef __CUDACC__
struct Block { };
FN u32 ld(const u32 *p) { return *(const volatile u32 *)p; }
FN u64 ld(const u64 *p) { return *(const volatile u64 *)p; }
FN void st(u32 *p, u32 v) { *(volatile u32 *)p = v; }
FN u32 cas(u32 *p, u32 a, u32 b) { return atomicCAS(p, a, b); }
FN u32 add(u32 *p, u32 v) { return atomicAdd(p, v); }
FN u64 sub1(u64 *p) { return atomicAdd((unsigned long long *)p, ~0ull); }
FN void put(u64 *p, u64 v) { atomicExch((unsigned long long *)p, v); }
FN void fence() { __threadfence(); }
FN u64 ticks() { return clock64(); }
FN void relax() { }
#else
struct Block { std::barrier<> bar{NT}; };
FN u32 ld(const u32 *p) { return __atomic_load_n(p, __ATOMIC_ACQUIRE); }
FN u64 ld(const u64 *p) { return __atomic_load_n(p, __ATOMIC_ACQUIRE); }
FN void st(u32 *p, u32 v) { __atomic_store_n(p, v, __ATOMIC_RELEASE); }
FN u32 cas(u32 *p, u32 a, u32 b) { __atomic_compare_exchange_n(p, &a, b, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE); return a; }
FN u32 add(u32 *p, u32 v) { return __atomic_fetch_add(p, v, __ATOMIC_ACQ_REL); }
FN u64 sub1(u64 *p) { return __atomic_fetch_sub(p, 1, __ATOMIC_ACQ_REL); }
FN void put(u64 *p, u64 v) { __atomic_store_n(p, v, __ATOMIC_RELEASE); }
FN void fence() { }
FN u64 ticks() { return std::chrono::steady_clock::now().time_since_epoch().count(); }
FN void relax() { std::this_thread::yield(); }
#endif

struct Ctx {
    const Params &P;
    Shared &S;
    Block &B;
    u32 tid;
    Counts *n;        // the counters in use: the block's own, or the global ones during a shared job
    u32 spare, spare_leaf; // a number that was handed out but not needed, because someone else made the same node

    FN void barrier() {
#ifdef __CUDACC__
        __syncthreads();
#else
        if (NT > 1) B.bar.arrive_and_wait();
#endif
    }
    /// Thread 0's value, for all.
    FN u32 share(u32 v) {
        if (tid == 0) S.b[0] = v;
        barrier();
        v = S.b[0];
        barrier();
        return v;
    }
};

BOTH u32 mix(u32 h) { h ^= h >> 16; h *= 0x85ebca6bu; h ^= h >> 13; h *= 0xc2b2ae35u; return h ^ h >> 16; }
BOTH u32 node_hash(const u32 *c) {
    u32 h = mix(c[0] + 0x9e3779b9u);
    h = mix(h * 5 + c[1]);
    h = mix(h * 5 + c[2]);
    return mix(h * 5 + c[3]);
}

// ---- nodes ----
FN u32 find_node(const Params &P, u32 i, u32 end, const u32 *c) {
    while (i != end) {
        const Node &q = P.nodes[i];
        // Another block may be writing next to this node, so these reads must not come from a stale cache line.
        if (ld(&q.c[0]) == c[0] && ld(&q.c[1]) == c[1] && ld(&q.c[2]) == c[2] && ld(&q.c[3]) == c[3]) return i;
        i = ld(&q.next);
    }
    return 0;
}
FN u32 node(Ctx &x, const u32 *c) {
    const Params &P = x.P;
    u32 *head = &P.heads[node_hash(c) & P.mask_heads];
    u32 first = ld(head), i = find_node(P, first, 0, c);
    if (i) return i;
    // The leader has checked that a phase cannot run out of numbers.
    i = x.spare ? x.spare : add(&x.n->nodes, 1);
    x.spare = 0;
    Node &q = P.nodes[i];
    for (u32 j = 0; j < 4; j++) st(&q.c[j], c[j]);
    st(&q.tag, P.clock << 8);
    for (;;) {
        st(&q.next, first);
        fence();
        u32 now = cas(head, first, i);
        if (now == first) return i;
        u32 j = find_node(P, now, first, c);
        if (j) {
            st(&q.c[0], 0); // unused, for the clean-up
            x.spare = i;
            return j;
        }
        first = now;
    }
}
FN u32 middle(Ctx &x, u32 n) { // not moved in time; level >= 2
    const Node *N = x.P.nodes;
    u32 k[4];
    for (u32 i = 0; i < 4; i++) k[i] = N[N[n].c[i]].c[3 - i];
    return node(x, k);
}
FN u32 want(const Params &P, u32 l) { return l - 1 <= P.k ? ANY : P.k; }

/// The stored result of a node that must have one.
FN u32 result(const Params &P, u32 n) { return n > TOP ? ld(&P.nodes[n].res) : n > 1 ? n - 1 : EMPTY_LEAF; }
FN u32 result2(const Params &P, u32 n) { return n > TOP ? ld(&P.nodes[n].res2) : EMPTY_LEAF; }

/// Puts a node of level l on the list, if its result is not known and nobody else has put it there.
FN void claim(Ctx &x, u32 l, u32 n, u32 list) {
    if (n <= TOP) return;
    const Params &P = x.P;
    u32 *tag = &P.nodes[n].tag, w = want(P, l), t = ld(tag);
    for (;;) {
        if ((t & 255) == w) {
            if (t >> 8 != P.clock) st(tag, P.clock << 8 | w); // used again: keep it longer
            return;
        }
        if ((t & 255) == BUSY) return;
        u32 now = cas(tag, t, P.clock << 8 | BUSY);
        if (now == t) break;
        t = now;
    }
    st(&P.arena[list + add(&x.n->todo, 1)], n);
}

// ---- one item of each kind of phase ----
FN void do_nine(Ctx &x, u32 l, u32 base, u32 n, u32 j) {
    const Params &P = x.P;
    const Node *N = P.nodes;
    const Node &q = N[ld(&P.arena[base + j / 9])];
    u32 y = j % 9 / 3, z = j % 9 % 3, c[4];
    for (u32 i = 0; i < 4; i++) {
        u32 v = y + (i >> 1), h = z + (i & 1);
        c[i] = N[q.c[(v >> 1) * 2 + (h >> 1)]].c[(v & 1) * 2 + (h & 1)];
    }
    u32 r = node(x, c);
    if (l - 1 <= P.k) claim(x, l - 1, r, base + 14 * n);
    else r = middle(x, r); // the step is smaller than this node could do
    st(&P.arena[base + n + j], r);
}
FN void do_four(Ctx &x, u32 l, u32 base, u32 n, u32 j) {
    const Params &P = x.P;
    u32 at = base + n + j / 4 * 9 + (j >> 1 & 1) * 3 + (j & 1), c[4];
    for (u32 i = 0; i < 4; i++) {
        c[i] = ld(&P.arena[at + (i >> 1) * 3 + (i & 1)]);
        if (l - 1 <= P.k) c[i] = result(P, c[i]);
    }
    u32 r = node(x, c);
    claim(x, l - 1, r, base + 14 * n);
    st(&P.arena[base + 10 * n + j], r);
}
FN void do_join(Ctx &x, u32 l, u32 base, u32 n, u32 j) {
    const Params &P = x.P;
    u32 c[4];
    for (u32 i = 0; i < 4; i++) {
        u32 h = ld(&P.arena[base + 10 * n + j * 4 + i]);
        // Blocks have an odd width: the first half step kept cells 37.., this one keeps 38.., together exactly 75.
        c[i] = l == 2 ? result2(P, h) : result(P, h);
    }
    Node &q = P.nodes[ld(&P.arena[base + j])];
    st(&q.res, node(x, c));
    fence();
    st(&q.tag, P.clock << 8 | want(P, l));
}

// ---- blocks of cells; here the whole block of threads works on one item ----
/// Finds or stores S.cut.
FN u32 leaf(Ctx &x) {
    const Params &P = x.P;
    Shared &S = x.S;
    if (x.tid == 0) S.h1 = S.h2 = 0;
    x.barrier();
    u32 a = 0, b = 0;
    for (u32 j = x.tid; j < LEAF_WORDS; j += NT) {
        u32 h = mix(S.cut[j] + j * 0x9e3779b9u + 1);
        a += h;
        b += mix(h ^ 0x5bd1e995u);
    }
    add(&S.h1, a);
    add(&S.h2, b);
    x.barrier();
    u64 h = (u64)S.h1 << 32 | S.h2;
    u32 *head = &P.leaf_heads[mix(S.h1) & P.mask_leaf_heads];
    u32 first = x.share(x.tid == 0 ? ld(head) : 0), end = 0, mine = 0;
    for (;;) {
        for (u32 i = first; i != end;) {
            const Leaf &q = P.leaves[i];
            if (x.tid == 0) {
                S.b[1] = ld(&q.hash) == h;
                S.b[2] = ld(&q.next);
                S.eq = 1;
            }
            x.barrier();
            u32 same = S.b[1], next = S.b[2];
            if (same) {
                for (u32 j = x.tid; j < LEAF_WORDS; j += NT)
                    if (ld(&q.d[j]) != S.cut[j]) st(&S.eq, 0);
                x.barrier();
                same = S.eq;
            }
            x.barrier();
            if (same) {
                if (mine && x.tid == 0) x.spare_leaf = mine;
                return i | LEAF;
            }
            i = next;
        }
        if (!mine) {
            u32 i = 0;
            if (x.tid == 0) {
                i = x.spare_leaf ? x.spare_leaf : add(&x.n->leaves, 1);
                x.spare_leaf = 0;
            }
            mine = x.share(i);
            for (u32 j = x.tid; j < LEAF_WORDS; j += NT) st(&P.leaves[mine].d[j], S.cut[j]);
            if (x.tid == 0) put(&P.leaves[mine].hash, h);
            fence();
            x.barrier();
        }
        u32 now = 0;
        if (x.tid == 0) {
            st(&P.leaves[mine].next, first);
            fence();
            now = cas(head, first, mine);
        }
        now = x.share(now);
        if (now == first) return mine | LEAF;
        end = first;
        first = now;
    }
}
FN u32 cut(Ctx &x, u32 m) {
    const u32 *f = x.S.field[0];
    for (u32 j = x.tid; j < LEAF_WORDS; j += NT) {
        u32 y = j / 3, w = j % 3, at = (m + y) * 5 + w + 1, s = m - 32;
        u32 v = f[at] >> s | f[at + 1] << (32 - s);
        x.S.cut[j] = w == 2 ? v & 0x7ff : v;
    }
    x.barrier();
    return leaf(x);
}
/// 2 x 2 blocks, 30 generations later.
BIGFN void do_leaf(Ctx &x, u32 base, u32 item) {
    const Params &P = x.P;
    Shared &S = x.S;
    Node &q = P.nodes[ld(&P.arena[base + item])];
    for (u32 j = x.tid; j < FIELD_WORDS; j += NT) {
        u32 y = j / 5, w = j % 5, h = y / 75 * 2, r = y % 75 * 3;
        const u32 *a = &P.leaves[q.c[h] & ~LEAF].d[r], *b = &P.leaves[q.c[h + 1] & ~LEAF].d[r];
        S.field[0][j] = w < 2 ? a[w] : w == 2 ? a[2] | b[0] << 11 : b[w - 3] >> 21 | b[w - 2] << 11;
    }
    x.barrier();
    for (u32 g = 0; g < STEP; g++) {
        const u32 *f = S.field[g & 1];
        u32 *o = S.field[~g & 1];
        // Every generation, one more ring of cells stops mattering.
        for (u32 j = x.tid; j < (148 - 2 * g) * 5; j += NT) {
            u32 at = (g + 1) * 5 + j, w = j % 5;
            u32 u = f[at - 5], c = f[at], d = f[at + 5];
            u32 lu = w ? f[at - 6] : 0, lc = w ? f[at - 1] : 0, ld_ = w ? f[at + 4] : 0;
            u32 ru = w < 4 ? f[at - 4] : 0, rc = w < 4 ? f[at + 1] : 0, rd = w < 4 ? f[at + 6] : 0;
            u32 ul = u << 1 | lu >> 31, ur = u >> 1 | ru << 31;
            u32 ml = c << 1 | lc >> 31, mr = c >> 1 | rc << 31;
            u32 dl = d << 1 | ld_ >> 31, dr = d >> 1 | rd << 31;
            u32 s1 = ul ^ u ^ ur, k1 = (ul & u) | (ur & (ul | u));
            u32 s2 = dl ^ d ^ dr, k2 = (dl & d) | (dr & (dl | d));
            u32 s3 = ml ^ mr, k3 = ml & mr;
            u32 s = s1 ^ s2 ^ s3, k4 = (s1 & s2) | (s3 & (s1 | s2));
            u32 twos = k1 ^ k2 ^ k3 ^ k4, four = ((k1 | k2) & (k3 | k4)) | (k1 & k2) | (k3 & k4);
            o[at] = twos & ~four & (s | c);
        }
        x.barrier();
    }
    u32 a = cut(x, 37), b = cut(x, 38);
    if (x.tid == 0) {
        st(&q.res, a);
        st(&q.res2, b);
        fence();
        st(&q.tag, P.clock << 8 | ANY);
    }
}

// ---- phases ----
FN u32 chunk(u32 op) { return op == OP_LEAF ? 1 : NT; }
FN void do_item(Ctx &x, u32 op, u32 l, u32 base, u32 n, u32 j) {
    if (op == OP_NINE) do_nine(x, l, base, n, j);
    else if (op == OP_FOUR) do_four(x, l, base, n, j);
    else do_join(x, l, base, n, j);
}
/// Takes chunks of shared jobs. The leader comes here to help until its job is done, the others until it says OP_QUIT.
BIGFN void help(Ctx &x, bool leader) {
    State &G = *x.P.st;
    Shared &S = x.S;
    for (;;) {
        if (x.tid == 0) {
            S.b[1] = 0;
            for (;;) {
                if ((u32)ld(&G.cursor) > BIAS) {
                    u32 left = (u32)sub1(&G.cursor);
                    if (left > BIAS) { S.b[1] = left - BIAS; break; } // the job cannot end before this chunk is done
                } else if (leader) break;
                relax();
            }
            fence();
        }
        x.barrier();
        u32 c = S.b[1];
        if (!c) { x.barrier(); break; }
        u32 op = ld(&G.op), l = ld(&G.l), base = ld(&G.base), items = ld(&G.items), n = l;
        x.barrier();
        if (op == OP_QUIT) {
            if (x.tid == 0) add(&G.done, 1);
            break;
        }
        // For these, `l` carries the level in its low byte and the frame's size above it.
        l = n & 255; n >>= 8;
        u32 from = (c - 1) * chunk(op);
        if (op == OP_LEAF) do_leaf(x, base, from);
        else if (from + x.tid < items) do_item(x, op, l, base, n, from + x.tid);
        fence();
        x.barrier();
        if (x.tid == 0) add(&G.done, 1);
    }
}
/// Publishes a job (thread 0 of block 0) and waits for it (all of block 0).
FN void everybody(Ctx &x, u32 op, u32 l, u32 base, u32 n, u32 items) {
    State &G = *x.P.st;
    u32 chunks = (items + chunk(op) - 1) / chunk(op);
    if (op == OP_QUIT) chunks = x.P.blocks - 1;
    if (x.tid == 0) {
        G.n = x.S.n;
        st(&G.op, op); st(&G.l, n << 8 | l); st(&G.base, base); st(&G.items, items); st(&G.done, 0);
        fence();
        put(&G.cursor, ((ld(&G.cursor) >> 32) + 1) << 32 | (BIAS + chunks));
    }
    x.n = &G.n;
    x.barrier();
    if (op != OP_QUIT) help(x, true);
    if (x.tid == 0) {
        while (ld(&G.done) != chunks) relax();
        fence();
        x.S.n.nodes = ld(&G.n.nodes); x.S.n.leaves = ld(&G.n.leaves); x.S.n.todo = ld(&G.n.todo);
    }
    fence();
    x.n = &x.S.n;
    x.barrier();
}
FN void phase(Ctx &x, u32 op, const Frame &f, u32 items) {
    if (x.P.blocks > 1 && items >= (op == OP_LEAF ? x.P.wide_leaf : x.P.wide)) {
        if (x.tid == 0) x.P.st->wide++;
        return everybody(x, op, f.l, f.base, f.n, items);
    }
    if (op == OP_LEAF) for (u32 j = 0; j < items; j++) do_leaf(x, f.base, j);
    else for (u32 j = x.tid; j < items; j += NT) do_item(x, op, f.l, f.base, f.n, j);
    x.barrier();
}

/// Adds an empty border until the field is large enough, and starts at the root. Thread 0 only.
FN void begin(Ctx &x) {
    const Params &P = x.P;
    State &G = *P.st;
    u32 l = G.level, n = G.root;
    G.low = l;
    x.S.sp = 0;
    x.S.n.todo = 0;
    while (l < G.low + 2 || l < P.k + 1) {
        u32 q[4];
        for (u32 i = 0; i < 4; i++) {
            u32 k[4] = {l - 1, l - 1, l - 1, l - 1};
            k[3 - i] = P.nodes[n].c[i];
            q[i] = node(x, k);
        }
        n = node(x, q);
        l++;
    }
    G.root = n;
    G.level = l;
    claim(x, l, n, 0);
    if (x.S.n.todo) { x.S.f[0] = Frame{0, 1, l, 0}; x.S.sp = 1; }
}
/// Takes the border off again where it is still empty. Thread 0 only.
FN void finish(Ctx &x) {
    const Params &P = x.P;
    State &G = *P.st;
    u32 l = G.level - 1, n = result(P, G.root);
    while (l > G.low) {
        bool bare = true;
        for (u32 i = 0; i < 4; i++)
            for (u32 j = 0; j < 4; j++) bare = bare && (j == 3 - i || P.nodes[P.nodes[n].c[i]].c[j] == l - 2);
        if (!bare) break;
        n = middle(x, n);
        l--;
    }
    G.root = n;
    G.level = l;
}

/// Block 0: walks the frames.
FN u32 lead(Ctx &x) {
    const Params &P = x.P;
    Shared &S = x.S;
    State &G = *P.st;
    u64 start = ticks();
    if (x.tid == 0) {
        S.n = G.n;
        if (P.begin) begin(x);
        else {
            S.sp = G.sp;
            for (u32 i = 0; i < S.sp; i++) S.f[i] = G.f[i];
        }
    }
    x.barrier();
    for (u32 round = 1;; round++) {
        u32 sp = S.sp;
        if (!sp) {
            if (x.tid == 0) finish(x);
            x.barrier();
            return DONE;
        }
        if ((round & 63) == 0 && x.share(ticks() - start > P.budget)) return RUNNING;
        Frame f = S.f[sp - 1];
        u32 op = f.l == 1 ? OP_LEAF : f.stage == 0 ? OP_NINE : f.stage == 1 ? OP_FOUR : OP_JOIN;
        u32 items = op == OP_NINE ? 9 * f.n : op == OP_FOUR ? 4 * f.n : f.n;
        if (S.n.nodes + 18ull * f.n + 1024 > P.cap_nodes) return NODES_FULL;
        if (op == OP_LEAF && S.n.leaves + 2ull * f.n > P.cap_leaves) return LEAVES_FULL;
        if (f.base + 23ull * f.n > P.cap_arena || sp == MAXF) return ARENA_FULL;
        x.barrier();
        if (x.tid == 0) {
            S.n.todo = 0;
            if (!f.stage) { G.phases++; G.work += f.n; if (op == OP_LEAF) G.leaf_runs += f.n; }
        }
        x.barrier();
        phase(x, op, f, items);
        if (x.tid == 0) {
            if (op == OP_LEAF || op == OP_JOIN) S.sp--;
            else {
                S.f[sp - 1].stage++;
                if (S.n.todo) S.f[S.sp++] = Frame{f.base + 14 * f.n, S.n.todo, f.l - 1, 0};
            }
        }
        x.barrier();
    }
}

FN void block_main(const Params &P, Shared &S, Block &B, u32 block, u32 tid) {
    u32 at = 2 * (block * NT + tid);
    Ctx x{P, S, B, tid, block ? &P.st->n : &S.n, P.spare[at], P.spare[at + 1]};
    if (block) help(x, false);
    else {
        u32 status = lead(x);
        x.barrier();
        if (P.blocks > 1) everybody(x, OP_QUIT, 0, 0, 0, 0);
        if (tid == 0) {
            State &G = *P.st;
            G.n = S.n;
            G.sp = S.sp;
            for (u32 i = 0; i < S.sp; i++) G.f[i] = S.f[i];
            G.status = status;
        }
    }
    P.spare[at] = x.spare;
    P.spare[at + 1] = x.spare_leaf;
}
