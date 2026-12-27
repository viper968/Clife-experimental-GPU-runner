//! A local web page in front of gol_engines. One thread owns the engine and answers
//! requests between steps; the engine itself spreads each step over all chosen cores.
mod load;
mod record;
mod sim;
mod squint;
mod tiles;

use sim::{Answer, Interrupt, Sim};
use std::{
    collections::HashMap,
    io::Write,
    sync::{Arc, Mutex, atomic::Ordering::SeqCst, mpsc},
    time::{Duration, Instant},
};
use tiny_http::{Header, Method, Request, Response, Server};

const PAGE: &str = include_str!("page.html");

/// A request that has reached the engine thread, with somewhere to send the answer.
struct Job {
    path: String,
    query: HashMap<String, String>,
    body: Vec<u8>,
    reply: mpsc::Sender<Answer>,
}

fn answer(req: Request, code: u16, kind: &str, body: Vec<u8>) {
    let mut r = Response::from_data(body).with_status_code(code);
    for (k, v) in [
        ("Content-Type", kind), ("Cache-Control", "no-store"), ("X-Content-Type-Options", "nosniff"), ("Referrer-Policy", "no-referrer"),
        ("Content-Security-Policy", "default-src 'none'; script-src 'unsafe-inline'; style-src 'unsafe-inline'; connect-src 'self'; frame-ancestors 'none'"),
    ] {
        r.add_header(Header::from_bytes(k, v).unwrap());
    }
    let _ = req.respond(r);
}

/// How many pages are open, and since when there have been none.
#[derive(Default)]
struct Pages(Mutex<(usize, Option<Instant>)>);

impl Pages {
    /// Holds one connection to an open page. The browser drops it when the page goes away,
    /// however that happens, and then writing to it fails.
    fn hold(&self, req: Request) {
        self.0.lock().unwrap().0 += 1;
        let mut w = req.into_writer();
        let mut send = |b: &[u8]| w.write_all(b).and_then(|()| w.flush());
        let mut ok = send(b"HTTP/1.1 200 OK\r\nContent-Type: application/octet-stream\r\nCache-Control: no-store\r\nX-Content-Type-Options: nosniff\r\nConnection: close\r\n\r\n.").is_ok();
        while ok {
            std::thread::sleep(Duration::from_millis(500));
            ok = send(b".").is_ok();
        }
        let mut p = self.0.lock().unwrap();
        p.0 -= 1;
        p.1 = Some(Instant::now());
    }

    /// How long all pages have been closed; `None` while one is open or before the first.
    fn closed(&self) -> Option<Duration> {
        let p = self.0.lock().unwrap();
        p.1.filter(|_| p.0 == 0).map(|t| t.elapsed())
    }
}

/// Returns when the last page has been closed for good. A reload comes back within the few
/// seconds; a recording that was not saved gets ten minutes, so it is not lost by accident.
fn wait_for_close(pages: &Pages, film: &record::Recorder, url: &str) {
    let mut told = false;
    loop {
        std::thread::sleep(Duration::from_millis(250));
        match pages.closed() {
            None => told = false,
            Some(t) if t < Duration::from_secs(5) => {}
            Some(t) if film.unsaved() && t < Duration::from_secs(600) => {
                if !told {
                    eprintln!("The page was closed with a recording that is not saved. Open {url} within 10 minutes to save it, or press Ctrl+C.");
                }
                told = true;
            }
            Some(_) => return,
        }
    }
}

fn serve(mut req: Request, host: &str, key: &str, jobs: &mpsc::Sender<Job>, stop: &Interrupt, film: &record::Recorder, pages: &Arc<Pages>) {
    // Only this computer can connect, and only a page that knows the random key gets an
    // answer, so other websites open in the browser cannot reach the engine.
    let host_ok = req.headers().iter().any(|h| h.field.equiv("Host") && h.value.as_str() == host);
    let url = req.url().to_string();
    let (path, query) = url.split_once('?').unwrap_or((&url, ""));
    let Some(path) = path.strip_prefix(&format!("/{key}/")).filter(|_| host_ok) else {
        return answer(req, 404, "text/plain", b"Not found".to_vec());
    };
    if path.is_empty() && *req.method() == Method::Get {
        return answer(req, 200, "text/html; charset=utf-8", PAGE.replace("@@MAX@@", &num_cpus::get().to_string()).replace("@@PHYS@@", &num_cpus::get_physical().to_string()).into());
    }
    if *req.method() != Method::Post {
        return answer(req, 405, "text/plain", b"Use POST".to_vec());
    }
    if path == "cancel" {
        stop.cancel();
        return answer(req, 200, "text/plain", vec![]);
    }
    if path == "alive" {
        let pages = pages.clone();
        std::thread::spawn(move || pages.hold(req));
        return;
    }
    let path = path.to_string();
    let query = sim::query(query);
    let mut body = Vec::new();
    if req.as_reader().read_to_end(&mut body).is_err() {
        return;
    }
    if let Some(what) = path.strip_prefix("film-") {
        // The recording does not need the engine, so it can be saved while a long step runs.
        return match film.run(what, &query, &body) {
            Ok(b) => answer(req, 200, "application/octet-stream", b),
            Err(m) => answer(req, 400, "text/plain; charset=utf-8", m.into_bytes()),
        };
    }
    let (reply, wait) = mpsc::channel();
    // Anything but a frame or a save replaces the state, so do not wait for a long step.
    let urgent = path != "frame" && path != "save" && path != "about" && path != "grid";
    if urgent {
        stop.waiting.fetch_add(1, SeqCst);
        stop.cancel();
    }
    let sent = jobs.send(Job { path, query, body, reply });
    let r = if sent.is_ok() { wait.recv().ok() } else { None };
    if urgent {
        stop.waiting.fetch_sub(1, SeqCst);
    }
    match r {
        Some(Ok(b)) => answer(req, 200, "application/octet-stream", b),
        Some(Err(m)) => answer(req, 400, "text/plain; charset=utf-8", m.into_bytes()),
        None => answer(req, 500, "text/plain; charset=utf-8", b"The engine stopped on this pattern. The file may be damaged. Restart the program to continue.".to_vec()),
    }
}

fn available_mib() -> u32 {
    let info = std::fs::read_to_string("/proc/meminfo").unwrap_or_default();
    let kb = info.lines().find_map(|l| l.strip_prefix("MemAvailable:")?.trim().split(' ').next()?.parse::<u64>().ok());
    (kb.unwrap_or(4 << 20) >> 10) as u32
}

/// Times five pictures without the page, to compare with the program in the gpu folder.
fn time_pictures(file: &str, every: u64, mem_mib: u32, cores: usize) -> Result<(), String> {
    let (p, ..) = load::parse(&std::fs::read(file).map_err(|e| e.to_string())?)?;
    let mut e = tiles::TileEngine::load(&p, mem_mib, cores, &Default::default()).ok_or("this pattern is not built from tiles")?;
    let k = (every / 30).trailing_zeros();
    println!("{cores} cores, steps of {} generations", 30u64 << k);
    for i in 1..=5 {
        let t = Instant::now();
        for _ in 0..every / (30 << k) {
            e.step(k).map_err(|_| "out of memory, use a larger --memory")?;
        }
        println!("picture {i}: {:.3} s | {} live cells", t.elapsed().as_secs_f64(), e.live_cells());
    }
    Ok(())
}

fn main() {
    let physical = num_cpus::get_physical();
    let mut bench = 0u64;
    let (mut cores, mut gb, mut port, mut file, mut browser, mut plain, mut stay) = (physical, 0f64, 0u16, None, true, false, false);
    let usage = "Usage: life-multicore [PATTERN] [--cores N] [--memory GB] [--port N] [--no-browser] [--no-tiles] [--stay] [--bench GENERATIONS]";
    let mut args = std::env::args().skip(1);
    let fail = |m: String| -> ! {
        eprintln!("{m}\n{usage}");
        std::process::exit(2)
    };
    while let Some(a) = args.next() {
        let mut value = || args.next().unwrap_or_else(|| fail(format!("{a} needs a value")));
        match a.as_str() {
            "--cores" => cores = value().parse().ok().filter(|n| (1..=num_cpus::get()).contains(n)).unwrap_or_else(|| fail(format!("--cores must be 1 to {}", num_cpus::get()))),
            "--memory" => gb = value().parse().ok().filter(|g| (0.1..=128.).contains(g)).unwrap_or_else(|| fail("--memory must be 0.1 to 128 (GB)".into())),
            "--port" => port = value().parse().unwrap_or_else(|_| fail("--port must be a number".into())),
            "--no-browser" => browser = false,
            "--no-tiles" => plain = true,
            "--stay" => stay = true,
            "--bench" => bench = value().parse().ok().filter(|n| *n >= 30 && n % 30 == 0).unwrap_or_else(|| fail("--bench must be a multiple of 30".into())),
            "-h" | "--help" => return println!("{usage}"),
            _ if a.starts_with('-') => fail(format!("Unknown option {a}")),
            _ => file = Some(a),
        }
    }
    // The table size is a power of two, so ask for the largest one that fits in half the free memory.
    let mem_mib = if gb > 0. { (gb * 1024.) as u32 } else { (available_mib() / 2).clamp(256, 64 << 10) };
    if bench > 0 {
        let f = file.unwrap_or_else(|| fail("--bench needs a pattern".into()));
        return time_pictures(&f, bench, mem_mib, cores).unwrap_or_else(|e| fail(format!("{f}: {e}")));
    }

    let server = Arc::new(Server::http(("127.0.0.1", port)).unwrap_or_else(|e| fail(format!("Could not start: {e}"))));
    let port = server.server_addr().to_ip().unwrap().port();
    let host = format!("127.0.0.1:{port}");
    let key = format!("{:016x}{:016x}", rand::random::<u64>(), rand::random::<u64>());
    let url = format!("http://{host}/{key}/");
    // gol_engines prints timings for every step to stdout; keep the terminal readable.
    // SAFETY: plain file descriptor calls on a path that always exists on Linux.
    unsafe {
        let null = libc::open(c"/dev/null".as_ptr(), libc::O_WRONLY);
        libc::dup2(null, 1);
    }

    let stop = Arc::new(Interrupt::default());
    let mut sim = Sim::new(cores, mem_mib, plain, stop.clone());
    if let Some(f) = file {
        let name = std::path::Path::new(&f).file_name().map_or(f.clone(), |n| n.to_string_lossy().into_owned());
        let r = std::fs::read(&f).map_err(|e| e.to_string()).and_then(|d| load::parse(&d)).and_then(|p| sim.open(p, &name));
        if let Err(e) = r {
            fail(format!("{f}: {e}"));
        }
    }
    eprintln!("Life viewer: {cores} of {physical} cores, up to {:.1} GB of memory.\nOpen {url}\n{}", f64::from(mem_mib) / 1024., if stay { "Press Ctrl+C here to quit." } else { "It stops by itself when you close the page, or press Ctrl+C here." });
    let (jobs, inbox) = mpsc::channel::<Job>();
    // Deep recursion on huge patterns needs a roomier stack than the default.
    // If the engine fails, its queue is gone, but the program stays up so the page can say so.
    std::thread::Builder::new().name("engine".into()).stack_size(256 << 20).spawn(move || {
        for j in inbox {
            let r = sim.run(&j.path, &j.query, &j.body);
            let _ = j.reply.send(r);
        }
    }).unwrap();
    let film = Arc::new(record::Recorder::default());
    let pages = Arc::new(Pages::default());
    for _ in 0..4 {
        let (pages, server, host, key, jobs, stop, film) = (pages.clone(), server.clone(), host.clone(), key.clone(), jobs.clone(), stop.clone(), film.clone());
        std::thread::spawn(move || {
            while let Ok(req) = server.recv() {
                serve(req, &host, &key, &jobs, &stop, &film, &pages);
            }
        });
    }
    drop(jobs);
    if browser {
        let _ = std::process::Command::new("xdg-open").arg(&url).stderr(std::process::Stdio::null()).spawn();
    }
    while stay {
        std::thread::park();
    }
    wait_for_close(&pages, &film, &url);
    std::process::exit(0); // at once, even in the middle of a long step
}
