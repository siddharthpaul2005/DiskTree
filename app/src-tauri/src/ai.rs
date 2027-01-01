// Built-in AI: downloads llama.cpp's `llama-server` and one open model on
// request, runs it as its own process on 127.0.0.1, and unloads it when idle.
//
// Nothing here ships in the installer. The runtime and models live under the
// app's local data folder (…\AppData\Local\com.disktree.app\ai) and can be
// removed from the app. Every download is pinned to a SHA-256 hash and is
// refused if the file doesn't match.
//
// Downloads use Windows' own curl.exe and archives are unpacked with
// Windows' own tar.exe (both ship with Windows 10 1803 and later), so the app
// carries no HTTP or zip library.

use std::io::{Read, Write};
use std::net::{TcpListener, TcpStream};
use std::path::{Path, PathBuf};
use std::process::{Child, Command, Stdio};
use std::sync::{Arc, Mutex};
use std::time::{Duration, Instant};

use serde::Serialize;
use sha2::{Digest, Sha256};
use tauri::{AppHandle, Manager, State};

/// llama.cpp build the runtime is pinned to
const RUNTIME_BUILD: &str = "b13852";

#[derive(Clone, Copy, Serialize)]
pub struct Item {
    pub id: &'static str,
    pub kind: &'static str, // "runtime" or "model"
    pub name: &'static str,
    pub file: &'static str,
    pub url: &'static str,
    pub size: u64,
    pub sha256: &'static str,
    pub license: &'static str,
    /// Models: the hardware tier it's meant for
    pub tier: &'static str,
    pub blurb: &'static str,
}

pub const CATALOG: &[Item] = &[
    Item {
        id: "runtime-cpu",
        kind: "runtime",
        name: "llama.cpp runtime (processor)",
        file: "llama-b13852-bin-win-cpu-x64.zip",
        url: "https://github.com/ggml-org/llama.cpp/releases/download/b13852/llama-b13852-bin-win-cpu-x64.zip",
        size: 27_840_354,
        sha256: "d3d98dda9616ec12ae3da1640e3b677a84c7945a8c1b79fcd5b937a61e8969d8",
        license: "MIT",
        tier: "",
        blurb: "Runs models on the processor. Works on any PC with AVX2.",
    },
    Item {
        id: "runtime-vulkan",
        kind: "runtime",
        name: "llama.cpp runtime (graphics card)",
        file: "llama-b13852-bin-win-vulkan-x64.zip",
        url: "https://github.com/ggml-org/llama.cpp/releases/download/b13852/llama-b13852-bin-win-vulkan-x64.zip",
        size: 31_258_848,
        sha256: "be9ab01bd55391629e8632b16af314a043e6b228c8ede02118f3bea07b31cdf9",
        license: "MIT",
        tier: "",
        blurb: "Runs models on the graphics card (NVIDIA, AMD or Intel) through Vulkan.",
    },
    Item {
        id: "qwen3-1.7b",
        kind: "model",
        name: "Qwen3 1.7B",
        file: "Qwen3-1.7B-Q4_K_M.gguf",
        url: "https://huggingface.co/ggml-org/Qwen3-1.7B-GGUF/resolve/main/Qwen3-1.7B-Q4_K_M.gguf",
        size: 1_282_439_264,
        sha256: "d2387ca2dbfee2ffabce7120d3770dadca0b293052bc2f0e138fdc940d9bc7b5",
        license: "Apache-2.0",
        tier: "small",
        blurb: "Small and quick. Fine for “what is this folder?” and short summaries on 8 GB laptops.",
    },
    Item {
        id: "qwen3-4b",
        kind: "model",
        name: "Qwen3 4B",
        file: "Qwen3-4B-Q4_K_M.gguf",
        url: "https://huggingface.co/Qwen/Qwen3-4B-GGUF/resolve/main/Qwen3-4B-Q4_K_M.gguf",
        size: 2_497_280_256,
        sha256: "7485fe6f11af29433bc51cab58009521f205840f5b4ae3a32fa7f92e8534fdf5",
        license: "Apache-2.0",
        tier: "standard",
        blurb: "The best balance. Better answers to questions, still fine without a graphics card on 16 GB.",
    },
    Item {
        id: "qwen3-8b",
        kind: "model",
        name: "Qwen3 8B",
        file: "Qwen3-8B-Q4_K_M.gguf",
        url: "https://huggingface.co/Qwen/Qwen3-8B-GGUF/resolve/main/Qwen3-8B-Q4_K_M.gguf",
        size: 5_027_783_488,
        sha256: "d98cdcbd03e17ce47681435b5150e34c1417f50b5c0019dd560e4882c5745785",
        license: "Apache-2.0",
        tier: "large",
        blurb: "The most capable. Needs a graphics card with 8 GB or more to feel quick.",
    },
];

fn item(id: &str) -> Result<&'static Item, String> {
    CATALOG.iter().find(|i| i.id == id).ok_or_else(|| format!("Unknown item: {id}"))
}

// ── State ────────────────────────────────────────────────────────

#[derive(Clone, Serialize, Default)]
pub struct Download {
    pub id: String,
    pub name: String,
    pub done: u64,
    pub total: u64,
    /// "downloading", "verifying", "unpacking", "done", "failed", "cancelled"
    pub state: String,
    pub error: String,
}

struct Server {
    child: Child,
    port: u16,
    model: String,
    runtime: String,
}

#[derive(Default)]
pub struct AiInner {
    download: Option<Download>,
    download_child: Option<Child>,
    server: Option<Server>,
    last_used: Option<Instant>,
    /// Bumped by Stop and Remove; a model still loading gives up when it changes
    load_generation: u64,
}

pub type SharedAi = Arc<Mutex<AiInner>>;

/// Unload the model after this long without a request
const IDLE: Duration = Duration::from_secs(10 * 60);

fn ai_dir(app: &AppHandle) -> Result<PathBuf, String> {
    app.path().app_local_data_dir().map(|d| d.join("ai")).map_err(|e| e.to_string())
}

fn runtime_dir(app: &AppHandle, runtime_id: &str) -> Result<PathBuf, String> {
    Ok(ai_dir(app)?.join("runtime").join(format!("{RUNTIME_BUILD}-{runtime_id}")))
}

fn model_path(app: &AppHandle, it: &Item) -> Result<PathBuf, String> {
    Ok(ai_dir(app)?.join("models").join(it.file))
}

/// llama-server.exe inside an unpacked runtime (the zip may or may not have a top folder)
fn find_server(dir: &Path) -> Option<PathBuf> {
    let direct = dir.join("llama-server.exe");
    if direct.exists() {
        return Some(direct);
    }
    std::fs::read_dir(dir).ok()?.flatten().find_map(|e| {
        let p = e.path().join("llama-server.exe");
        p.exists().then_some(p)
    })
}

fn installed(app: &AppHandle, it: &Item) -> bool {
    match it.kind {
        "runtime" => runtime_dir(app, it.id).ok().and_then(|d| find_server(&d)).is_some(),
        _ => model_path(app, it)
            .ok()
            .and_then(|p| std::fs::metadata(p).ok())
            .map(|m| m.len() == it.size)
            .unwrap_or(false),
    }
}

fn dir_size(p: &Path) -> u64 {
    let Ok(rd) = std::fs::read_dir(p) else { return 0 };
    rd.flatten()
        .map(|e| match e.metadata() {
            Ok(m) if m.is_dir() => dir_size(&e.path()),
            Ok(m) => m.len(),
            Err(_) => 0,
        })
        .sum()
}

#[cfg(windows)]
fn no_window(cmd: &mut Command) {
    use std::os::windows::process::CommandExt;
    cmd.creation_flags(0x0800_0000); // CREATE_NO_WINDOW
}
#[cfg(not(windows))]
fn no_window(_: &mut Command) {}

/// Windows' own copy of a tool (curl.exe, tar.exe), never another one that
/// happens to be earlier on PATH, such as Git's GNU tar, which can't read zip.
fn system_tool(name: &str) -> PathBuf {
    let root = std::env::var_os("SystemRoot").map(PathBuf::from).unwrap_or_else(|| PathBuf::from(r"C:\Windows"));
    let p = root.join("System32").join(name);
    if p.exists() { p } else { PathBuf::from(name) }
}

fn sha256_file(p: &Path) -> std::io::Result<String> {
    let mut f = std::fs::File::open(p)?;
    let mut h = Sha256::new();
    let mut buf = vec![0u8; 1 << 20];
    loop {
        let n = f.read(&mut buf)?;
        if n == 0 {
            break;
        }
        h.update(&buf[..n]);
    }
    Ok(h.finalize().iter().map(|b| format!("{b:02x}")).collect())
}

// ── Commands ─────────────────────────────────────────────────────

#[derive(Serialize)]
pub struct ItemStatus {
    #[serde(flatten)]
    item: Item,
    installed: bool,
}

#[derive(Serialize)]
pub struct AiStatus {
    dir: String,
    items: Vec<ItemStatus>,
    /// Bytes used by everything downloaded
    used: u64,
    download: Option<Download>,
    running: Option<RunningInfo>,
}

#[derive(Serialize, Clone)]
pub struct RunningInfo {
    port: u16,
    model: String,
    runtime: String,
}

// Every command here is async so it runs off the main thread: a synchronous
// command that waits (on the lock, on a process, on the disk) freezes the
// whole window until it returns.

#[tauri::command]
pub async fn ai_status(app: AppHandle, ai: State<'_, SharedAi>) -> Result<AiStatus, String> {
    let dir = ai_dir(&app)?;
    let mut inner = ai.lock().unwrap();
    // A server that died by itself is forgotten
    if let Some(s) = inner.server.as_mut() {
        if matches!(s.child.try_wait(), Ok(Some(_))) {
            inner.server = None;
        }
    }
    Ok(AiStatus {
        dir: dir.display().to_string(),
        items: CATALOG.iter().map(|i| ItemStatus { item: *i, installed: installed(&app, i) }).collect(),
        used: dir_size(&dir),
        download: inner.download.clone(),
        running: inner.server.as_ref().map(|s| RunningInfo {
            port: s.port,
            model: s.model.clone(),
            runtime: s.runtime.clone(),
        }),
    })
}

/// Downloads one runtime or model in the background; poll ai_status for progress.
#[tauri::command]
pub async fn ai_download(app: AppHandle, ai: State<'_, SharedAi>, id: String) -> Result<(), String> {
    let it = item(&id)?;
    {
        let mut inner = ai.lock().unwrap();
        if inner.download.as_ref().map(|d| matches!(d.state.as_str(), "downloading" | "verifying" | "unpacking")).unwrap_or(false) {
            return Err("Another download is still running.".into());
        }
        inner.download = Some(Download {
            id: it.id.into(),
            name: it.name.into(),
            total: it.size,
            state: "downloading".into(),
            ..Default::default()
        });
    }
    let shared = ai.inner().clone();
    std::thread::spawn(move || {
        let result = run_download(&app, &shared, it);
        let mut inner = shared.lock().unwrap();
        inner.download_child = None;
        if let Some(d) = inner.download.as_mut() {
            match result {
                Ok(()) => d.state = "done".into(),
                Err(e) if d.state == "cancelled" => d.error = e,
                Err(e) => {
                    d.state = "failed".into();
                    d.error = e;
                }
            }
        }
    });
    Ok(())
}

fn set_dl(shared: &SharedAi, f: impl FnOnce(&mut Download)) {
    if let Some(d) = shared.lock().unwrap().download.as_mut() {
        f(d);
    }
}

fn run_download(app: &AppHandle, shared: &SharedAi, it: &'static Item) -> Result<(), String> {
    let base = ai_dir(app)?;
    let tmp_dir = base.join("downloads");
    std::fs::create_dir_all(&tmp_dir).map_err(|e| e.to_string())?;
    let part = tmp_dir.join(format!("{}.part", it.file));

    let mut cmd = Command::new(system_tool("curl.exe"));
    // -C - resumes a partial download from where it stopped. Slow or flaky
    // connections are normal: retry dropped connections many times, and treat
    // a minute under 1 KB/s as dropped, resuming where it left off.
    cmd.args(["-L", "--fail", "--silent", "--show-error", "-C", "-"])
        .args(["--retry", "30", "--retry-all-errors", "--retry-delay", "3", "--retry-max-time", "0"])
        .args(["--speed-limit", "1024", "--speed-time", "60", "-o"])
        .arg(&part)
        .arg(it.url)
        .stdin(Stdio::null())
        .stdout(Stdio::null())
        .stderr(Stdio::piped());
    no_window(&mut cmd);
    let child = cmd.spawn().map_err(|e| format!("Couldn't start the download: {e}"))?;
    shared.lock().unwrap().download_child = Some(child);

    // Report progress from the file size until curl exits
    let status = loop {
        std::thread::sleep(Duration::from_millis(400));
        let size = std::fs::metadata(&part).map(|m| m.len()).unwrap_or(0);
        set_dl(shared, |d| d.done = size);
        let mut inner = shared.lock().unwrap();
        let Some(c) = inner.download_child.as_mut() else {
            return Err("Cancelled.".into());
        };
        if let Ok(Some(st)) = c.try_wait() {
            let mut err = String::new();
            if let Some(mut e) = c.stderr.take() {
                let _ = e.read_to_string(&mut err);
            }
            break (st, err);
        }
    };
    if shared.lock().unwrap().download.as_ref().map(|d| d.state == "cancelled").unwrap_or(false) {
        return Err("Cancelled.".into());
    }
    if !status.0.success() {
        return Err(format!("The download failed. {}", status.1.trim()));
    }

    set_dl(shared, |d| d.state = "verifying".into());
    let got = sha256_file(&part).map_err(|e| e.to_string())?;
    if got != it.sha256 {
        let _ = std::fs::remove_file(&part);
        return Err("The downloaded file didn't match its expected fingerprint (SHA-256), so it was deleted. Try again.".into());
    }

    if it.kind == "runtime" {
        set_dl(shared, |d| d.state = "unpacking".into());
        let dest = runtime_dir(app, it.id)?;
        let _ = std::fs::remove_dir_all(&dest);
        std::fs::create_dir_all(&dest).map_err(|e| e.to_string())?;
        let mut tar = Command::new(system_tool("tar.exe"));
        tar.arg("-xf").arg(&part).arg("-C").arg(&dest).stdin(Stdio::null()).stdout(Stdio::null()).stderr(Stdio::null());
        no_window(&mut tar);
        let ok = tar.status().map(|s| s.success()).unwrap_or(false);
        let _ = std::fs::remove_file(&part);
        if !ok || find_server(&dest).is_none() {
            let _ = std::fs::remove_dir_all(&dest);
            return Err("Couldn't unpack the runtime.".into());
        }
    } else {
        let dest = model_path(app, it)?;
        std::fs::create_dir_all(dest.parent().unwrap()).map_err(|e| e.to_string())?;
        let _ = std::fs::remove_file(&dest);
        std::fs::rename(&part, &dest).map_err(|e| e.to_string())?;
    }
    Ok(())
}

#[tauri::command]
pub async fn ai_cancel_download(ai: State<'_, SharedAi>) -> Result<(), String> {
    let mut inner = ai.lock().unwrap();
    if let Some(d) = inner.download.as_mut() {
        if d.state == "downloading" {
            d.state = "cancelled".into();
        }
    }
    if let Some(mut c) = inner.download_child.take() {
        let _ = c.kill();
    }
    Ok(())
}

/// Deletes a model or runtime ("all" deletes everything). Returns bytes freed.
#[tauri::command]
pub async fn ai_remove(app: AppHandle, ai: State<'_, SharedAi>, id: String) -> Result<u64, String> {
    {
        let mut inner = ai.lock().unwrap();
        if inner.download.as_ref().map(|d| matches!(d.state.as_str(), "downloading" | "verifying" | "unpacking")).unwrap_or(false) {
            return Err("A download is still running. Cancel it first.".into());
        }
        // Stop the running model, and one that is still loading
        inner.load_generation += 1;
        stop_server(&mut inner);
    }
    let base = ai_dir(&app)?;
    let target = if id == "all" {
        base.clone()
    } else {
        let it = item(&id)?;
        if it.kind == "runtime" { runtime_dir(&app, it.id)? } else { model_path(&app, it)? }
    };
    tauri::async_runtime::spawn_blocking(move || {
        let freed = if target.is_dir() { dir_size(&target) } else { std::fs::metadata(&target).map(|m| m.len()).unwrap_or(0) };
        // Windows keeps a model file locked for a moment after its server exits
        let mut last = None;
        for _ in 0..20 {
            let r = if target.is_dir() { std::fs::remove_dir_all(&target) } else { std::fs::remove_file(&target) };
            match r {
                Ok(()) => return Ok(freed),
                Err(e) if e.kind() == std::io::ErrorKind::NotFound => return Ok(freed),
                Err(e) => last = Some(e),
            }
            std::thread::sleep(Duration::from_millis(300));
        }
        Err(format!("Couldn't remove it: {}", last.map(|e| e.to_string()).unwrap_or_default()))
    })
    .await
    .map_err(|e| e.to_string())?
}

fn stop_server(inner: &mut AiInner) {
    if let Some(mut s) = inner.server.take() {
        let _ = s.child.kill();
        let _ = s.child.wait();
    }
}

fn free_port() -> Result<u16, String> {
    let l = TcpListener::bind("127.0.0.1:0").map_err(|e| e.to_string())?;
    Ok(l.local_addr().map_err(|e| e.to_string())?.port())
}

fn healthy(port: u16) -> bool {
    let Ok(mut s) = TcpStream::connect_timeout(&([127, 0, 0, 1], port).into(), Duration::from_millis(500)) else {
        return false;
    };
    let _ = s.set_read_timeout(Some(Duration::from_secs(2)));
    if s.write_all(b"GET /health HTTP/1.0\r\nHost: 127.0.0.1\r\n\r\n").is_err() {
        return false;
    }
    let mut buf = [0u8; 64];
    let n = s.read(&mut buf).unwrap_or(0);
    std::str::from_utf8(&buf[..n]).map(|t| t.contains(" 200 ")).unwrap_or(false)
}

/// Starts (or reuses) llama-server with a model. Returns its port.
/// `threads`: processor threads to use; the UI passes about half the cores
/// so the PC stays responsive. `gpu_layers`: 0 for processor only.
#[tauri::command]
pub async fn ai_start(app: AppHandle, ai: State<'_, SharedAi>, model: String, runtime: String, threads: u32, gpu_layers: u32) -> Result<u16, String> {
    let m = item(&model)?;
    let r = item(&runtime)?;
    if m.kind != "model" || r.kind != "runtime" {
        return Err("Pick a model and a runtime.".into());
    }
    {
        let mut inner = ai.lock().unwrap();
        inner.last_used = Some(Instant::now());
        if let Some(s) = inner.server.as_mut() {
            let alive = matches!(s.child.try_wait(), Ok(None));
            if alive && s.model == model && s.runtime == runtime {
                return Ok(s.port);
            }
        }
        stop_server(&mut inner);
    }
    let generation = ai.lock().unwrap().load_generation;
    let exe = find_server(&runtime_dir(&app, r.id)?).ok_or("The runtime isn't downloaded yet.")?;
    let model_file = model_path(&app, m)?;
    if !installed(&app, m) {
        return Err("The model isn't downloaded yet.".into());
    }
    let port = free_port()?;
    let mut cmd = Command::new(&exe);
    cmd.current_dir(exe.parent().unwrap())
        .arg("-m").arg(&model_file)
        .args(["--host", "127.0.0.1", "--port", &port.to_string()])
        .args(["-c", "8192", "-t", &threads.max(1).to_string()])
        .args(["--jinja", "--no-webui", "--parallel", "1"])
        .stdin(Stdio::null())
        .stdout(Stdio::null())
        .stderr(Stdio::null());
    if gpu_layers > 0 {
        // On a graphics card, llama.cpp measures the card's free memory and
        // puts as many layers on it as fit, the rest on the processor. Flash
        // attention and an 8-bit conversation memory leave more room for layers.
        cmd.args(["-ngl", "auto", "--fit", "on", "--fit-target", "512"])
            .args(["-fa", "on", "-ctk", "q8_0", "-ctv", "q8_0"]);
    } else {
        cmd.args(["-ngl", "0"]);
    }
    no_window(&mut cmd);
    let mut child = cmd.spawn().map_err(|e| format!("Couldn't start the AI: {e}"))?;

    // Loading takes a few seconds; give up after 2 minutes
    let start = Instant::now();
    loop {
        if let Ok(Some(st)) = child.try_wait() {
            return Err(format!("The AI stopped while loading ({st}). The model may not fit in memory."));
        }
        if ai.lock().unwrap().load_generation != generation {
            let _ = child.kill();
            let _ = child.wait();
            return Err("Stopped.".into());
        }
        if healthy(port) {
            break;
        }
        if start.elapsed() > Duration::from_secs(120) {
            let _ = child.kill();
            return Err("The AI took too long to load.".into());
        }
        tokio_sleep(Duration::from_millis(300)).await;
    }
    let mut inner = ai.lock().unwrap();
    stop_server(&mut inner);
    inner.server = Some(Server { child, port, model, runtime });
    inner.last_used = Some(Instant::now());
    Ok(port)
}

async fn tokio_sleep(d: Duration) {
    // Tauri's async runtime: sleep without blocking it
    tauri::async_runtime::spawn_blocking(move || std::thread::sleep(d)).await.ok();
}

#[tauri::command]
pub async fn ai_stop(ai: State<'_, SharedAi>) -> Result<(), String> {
    let mut inner = ai.lock().unwrap();
    inner.load_generation += 1;
    stop_server(&mut inner);
    Ok(())
}

/// Marks the AI as in use, so it isn't unloaded while someone is asking.
#[tauri::command]
pub async fn ai_touch(ai: State<'_, SharedAi>) -> Result<(), String> {
    ai.lock().unwrap().last_used = Some(Instant::now());
    Ok(())
}

/// Unloads the model after IDLE without use. Runs for the app's lifetime.
pub fn start_idle_watch(ai: SharedAi) {
    std::thread::spawn(move || loop {
        std::thread::sleep(Duration::from_secs(30));
        let mut inner = ai.lock().unwrap();
        if inner.server.is_some() && inner.last_used.map(|t| t.elapsed() > IDLE).unwrap_or(true) {
            stop_server(&mut inner);
        }
    });
}

/// On exit: stop the model and any download.
pub fn shutdown(ai: &SharedAi) {
    let mut inner = ai.lock().unwrap();
    stop_server(&mut inner);
    if let Some(mut c) = inner.download_child.take() {
        let _ = c.kill();
    }
}
