// DiskTree desktop shell.
//
// The C++ engine ships next to this executable as `disktree-engine.exe`.
// On start we launch it as `serve --port 0 --token <random> --parent-pid <us>`,
// read the `{"event":"ready","port":N}` line it prints, and hand the port and
// token to the web UI through the `engine_info` command. The engine binds to
// 127.0.0.1 only, refuses requests without the token, and exits by itself if
// this process dies.
//
// "Restart as administrator" starts an elevated copy through the Windows
// permission prompt with `--wait-pid <us> [--rescan <path>]`, then exits.
// The copy waits for this process to be gone (so the single-instance check
// doesn't hand off to it), and the UI asks for the path to rescan.

mod ai;

use std::io::{BufRead, BufReader};
use std::path::PathBuf;
use std::process::{Child, Command, Stdio};
use std::sync::{Arc, Condvar, Mutex};
use std::time::Duration;

use serde::{Deserialize, Serialize};
use tauri::menu::{Menu, MenuItem};
use tauri::tray::{MouseButton, MouseButtonState, TrayIconBuilder, TrayIconEvent};
use tauri::{AppHandle, Emitter, Manager, RunEvent, State};

#[derive(Clone, Serialize, Debug)]
pub struct EngineInfo {
    port: u16,
    token: String,
    pid: u32,
}

#[derive(Default)]
enum EngineState {
    #[default]
    Starting,
    Ready(EngineInfo),
    Failed(String),
}

#[derive(Default)]
struct Engine {
    state: Mutex<EngineState>,
    changed: Condvar,
    child: Mutex<Option<Child>>,
}

type SharedEngine = Arc<Engine>;

/// Folder to rescan right after a restart as administrator; the UI takes it once.
#[derive(Default)]
struct StartupScan(Mutex<Option<String>>);

#[derive(Default)]
struct LaunchArgs {
    wait_pid: Option<u32>,
    rescan: Option<String>,
}

fn parse_args() -> LaunchArgs {
    let mut out = LaunchArgs::default();
    let mut args = std::env::args().skip(1);
    while let Some(a) = args.next() {
        match a.as_str() {
            "--wait-pid" => out.wait_pid = args.next().and_then(|v| v.parse().ok()),
            "--rescan" => out.rescan = args.next().filter(|v| !v.is_empty()),
            _ => {}
        }
    }
    out
}

#[cfg(windows)]
mod win {
    use std::ffi::OsStr;
    use std::os::windows::ffi::OsStrExt;
    use windows_sys::Win32::Foundation::{CloseHandle, GetLastError, ERROR_CANCELLED};
    use windows_sys::Win32::System::Threading::{OpenProcess, WaitForSingleObject, PROCESS_SYNCHRONIZE};
    use windows_sys::Win32::UI::Shell::{ShellExecuteExW, SEE_MASK_NOCLOSEPROCESS, SHELLEXECUTEINFOW};
    use windows_sys::Win32::UI::WindowsAndMessaging::SW_SHOWNORMAL;

    fn wide(s: &OsStr) -> Vec<u16> {
        s.encode_wide().chain(Some(0)).collect()
    }

    /// Starts `exe` elevated; Windows shows its permission prompt first.
    /// Err("cancelled") when the user says no.
    pub fn run_as_admin(exe: &std::path::Path, params: &str) -> Result<(), String> {
        let verb = wide(OsStr::new("runas"));
        let file = wide(exe.as_os_str());
        let args = wide(OsStr::new(params));
        // SAFETY: a zeroed SHELLEXECUTEINFOW is valid; the strings outlive the call
        let mut info: SHELLEXECUTEINFOW = unsafe { std::mem::zeroed() };
        info.cbSize = std::mem::size_of::<SHELLEXECUTEINFOW>() as u32;
        info.fMask = SEE_MASK_NOCLOSEPROCESS;
        info.lpVerb = verb.as_ptr();
        info.lpFile = file.as_ptr();
        info.lpParameters = args.as_ptr();
        info.nShow = SW_SHOWNORMAL as i32;
        if unsafe { ShellExecuteExW(&mut info) } == 0 {
            let err = unsafe { GetLastError() };
            return Err(if err == ERROR_CANCELLED {
                "cancelled".into()
            } else {
                format!("Windows could not restart DiskTree (error {err})")
            });
        }
        if !info.hProcess.is_null() {
            unsafe { CloseHandle(info.hProcess) };
        }
        Ok(())
    }

    /// Waits up to `ms` for process `pid` to exit (returns at once if it already has).
    pub fn wait_for_exit(pid: u32, ms: u32) {
        unsafe {
            let h = OpenProcess(PROCESS_SYNCHRONIZE, 0, pid);
            if !h.is_null() {
                WaitForSingleObject(h, ms);
                CloseHandle(h);
            }
        }
    }
}

fn random_token() -> String {
    let mut buf = [0u8; 24];
    getrandom::fill(&mut buf).expect("OS random generator unavailable");
    buf.iter().map(|b| format!("{b:02x}")).collect()
}

fn engine_path() -> Result<PathBuf, String> {
    let exe = std::env::current_exe().map_err(|e| e.to_string())?;
    let dir = exe.parent().ok_or("no exe directory")?;
    let name = if cfg!(windows) { "disktree-engine.exe" } else { "disktree-engine" };
    let p = dir.join(name);
    if p.exists() {
        Ok(p)
    } else {
        Err(format!("Engine not found at {}", p.display()))
    }
}

fn set_state(engine: &Engine, s: EngineState) {
    *engine.state.lock().unwrap() = s;
    engine.changed.notify_all();
}

fn start_engine(app: &AppHandle, engine: SharedEngine) {
    let path = match engine_path() {
        Ok(p) => p,
        Err(e) => {
            set_state(&engine, EngineState::Failed(e.clone()));
            let _ = app.emit("engine-failed", e);
            return;
        }
    };
    let token = random_token();
    let mut cmd = Command::new(&path);
    cmd.args(["serve", "--port", "0", "--token", &token, "--parent-pid"])
        .arg(std::process::id().to_string())
        .stdin(Stdio::null())
        .stdout(Stdio::piped())
        .stderr(Stdio::piped());
    #[cfg(windows)]
    {
        use std::os::windows::process::CommandExt;
        const CREATE_NO_WINDOW: u32 = 0x0800_0000;
        cmd.creation_flags(CREATE_NO_WINDOW);
    }

    let mut child = match cmd.spawn() {
        Ok(c) => c,
        Err(e) => {
            let msg = format!("Could not start the engine: {e}");
            set_state(&engine, EngineState::Failed(msg.clone()));
            let _ = app.emit("engine-failed", msg);
            return;
        }
    };
    let stdout = child.stdout.take();
    let stderr = child.stderr.take();
    *engine.child.lock().unwrap() = Some(child);

    if let Some(err) = stderr {
        std::thread::spawn(move || {
            for line in BufReader::new(err).lines().map_while(Result::ok) {
                eprintln!("[engine] {line}");
            }
        });
    }

    let app = app.clone();
    std::thread::spawn(move || {
        let mut announced = false;
        if let Some(out) = stdout {
            for line in BufReader::new(out).lines().map_while(Result::ok) {
                if announced {
                    continue;
                }
                let Ok(v) = serde_json::from_str::<serde_json::Value>(&line) else { continue };
                if v["event"] == "ready" {
                    let info = EngineInfo {
                        port: v["port"].as_u64().unwrap_or(0) as u16,
                        token: token.clone(),
                        pid: v["pid"].as_u64().unwrap_or(0) as u32,
                    };
                    set_state(&engine, EngineState::Ready(info.clone()));
                    let _ = app.emit("engine-ready", info);
                    announced = true;
                }
            }
        }
        // stdout closed: the engine has exited
        let msg = "The DiskTree engine stopped unexpectedly".to_string();
        set_state(&engine, EngineState::Failed(msg.clone()));
        let _ = app.emit("engine-failed", msg);
    });
}

fn stop_engine(engine: &Engine) {
    if let Some(mut child) = engine.child.lock().unwrap().take() {
        let _ = child.kill();
        let _ = child.wait();
    }
}

/// Port and token of the running engine; waits up to 15 s for start-up.
#[tauri::command]
fn engine_info(engine: State<'_, SharedEngine>) -> Result<EngineInfo, String> {
    let guard = engine.state.lock().unwrap();
    let (guard, _) = engine
        .changed
        .wait_timeout_while(guard, Duration::from_secs(15), |s| matches!(s, EngineState::Starting))
        .unwrap();
    match &*guard {
        EngineState::Ready(i) => Ok(i.clone()),
        EngineState::Failed(e) => Err(e.clone()),
        EngineState::Starting => Err("The engine did not start within 15 seconds".into()),
    }
}

/// Starts a fresh engine after a failure.
#[tauri::command]
fn restart_engine(app: AppHandle, engine: State<'_, SharedEngine>) {
    stop_engine(&engine);
    set_state(&engine, EngineState::Starting);
    start_engine(&app, engine.inner().clone());
}

/// "mica" on Windows 11 (the window is translucent), otherwise "opaque".
#[tauri::command]
fn glass_mode() -> &'static str {
    if mica_supported() { "mica" } else { "opaque" }
}

/// Restarts DiskTree with administrator rights so scans can read every
/// folder. `rescan` is scanned again as soon as the new window is up.
#[tauri::command]
fn restart_as_admin(app: AppHandle, rescan: Option<String>) -> Result<(), String> {
    #[cfg(windows)]
    {
        let exe = std::env::current_exe().map_err(|e| e.to_string())?;
        let mut params = format!("--wait-pid {}", std::process::id());
        // Windows paths can't contain quotes, so quoting is enough
        if let Some(p) = rescan.filter(|p| !p.contains('"')) {
            // A trailing backslash would escape the closing quote: "C:\" -> C:"
            let p = if p.ends_with('\\') { format!("{p}\\") } else { p };
            params.push_str(&format!(" --rescan \"{p}\""));
        }
        win::run_as_admin(&exe, &params)?;
        app.exit(0);
        Ok(())
    }
    #[cfg(not(windows))]
    {
        let _ = (app, rescan);
        Err("Restarting as administrator is only available on Windows".into())
    }
}

/// The folder to rescan after a restart as administrator, once.
#[tauri::command]
fn take_startup_scan(scan: State<'_, StartupScan>) -> Option<String> {
    scan.0.lock().unwrap().take()
}

#[tauri::command]
fn app_version(app: AppHandle) -> String {
    app.package_info().version.to_string()
}

#[cfg(windows)]
fn mica_supported() -> bool {
    windows_version::OsVersion::current().build >= 22000
}
#[cfg(not(windows))]
fn mica_supported() -> bool {
    false
}

// ── Desktop widgets ──────────────────────────────────────────────
// Small windows on the desktop (widget.html), each showing one thing: drive
// space, disk health, one folder's size and so on. The list, with where each one was
// left on screen, is kept in the app's config folder (widgets.json), so they
// come back at the next start.

const WIDGET_W: f64 = 300.0;
const WIDGET_H: f64 = 230.0;
const WIDGET_KINDS: [&str; 8] = ["drives", "drive", "health", "folder", "cleanup", "largest", "trend", "ask"];

#[derive(Serialize, Deserialize, Clone, Debug)]
struct WidgetSpec {
    id: String,
    kind: String,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    path: Option<String>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    x: Option<f64>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    y: Option<f64>,
}

static WIDGETS_LOCK: Mutex<()> = Mutex::new(());

fn widgets_file(app: &AppHandle) -> Option<PathBuf> {
    app.path().app_config_dir().ok().map(|d| d.join("widgets.json"))
}

fn load_widgets(app: &AppHandle) -> Vec<WidgetSpec> {
    let Some(f) = widgets_file(app) else { return Vec::new() };
    let mut list: Vec<WidgetSpec> = std::fs::read(&f).ok()
        .and_then(|b| serde_json::from_slice(&b).ok())
        .unwrap_or_default();
    // Older versions kept one drive widget, remembered by a flag file
    if let Ok(dir) = app.path().app_config_dir() {
        let flag = dir.join("widget-open");
        if flag.exists() {
            if !list.iter().any(|w| w.id == "drives") {
                list.push(WidgetSpec { id: "drives".into(), kind: "drives".into(), path: None, x: None, y: None });
            }
            let _ = std::fs::remove_file(flag);
            save_widgets(app, &list);
        }
    }
    list.retain(|w| WIDGET_KINDS.contains(&w.kind.as_str()));
    list
}

fn save_widgets(app: &AppHandle, list: &[WidgetSpec]) {
    if let Some(f) = widgets_file(app) {
        let _ = std::fs::create_dir_all(f.parent().unwrap_or(&f));
        if let Ok(b) = serde_json::to_vec_pretty(list) {
            let _ = std::fs::write(&f, b);
        }
    }
}

fn update_widgets(app: &AppHandle, f: impl FnOnce(&mut Vec<WidgetSpec>)) -> Vec<WidgetSpec> {
    let _g = WIDGETS_LOCK.lock().unwrap();
    let mut list = load_widgets(app);
    f(&mut list);
    save_widgets(app, &list);
    list
}

fn widget_label(id: &str) -> String {
    format!("widget-{id}")
}

/// Percent-encodes a query value (paths contain backslashes, spaces, '&'...).
fn query_value(s: &str) -> String {
    let mut out = String::new();
    for b in s.bytes() {
        match b {
            b'A'..=b'Z' | b'a'..=b'z' | b'0'..=b'9' | b'-' | b'_' | b'.' | b'~' => out.push(b as char),
            _ => out.push_str(&format!("%{b:02X}")),
        }
    }
    out
}

/// Makes the desktop the owner of a widget's window. Without this, "Show
/// desktop" (Win+D, the corner of the taskbar, a three-finger swipe) raises
/// the desktop in front of the widget and it seems to vanish.
#[cfg(windows)]
fn attach_to_desktop(w: &tauri::WebviewWindow) {
    use windows_sys::Win32::UI::WindowsAndMessaging::{
        FindWindowW, GetWindow, SetWindowLongPtrW, GWLP_HWNDPARENT, GW_OWNER,
    };
    let Ok(hwnd) = w.hwnd() else { return };
    let hwnd = hwnd.0 as windows_sys::Win32::Foundation::HWND;
    let class: Vec<u16> = "Progman\0".encode_utf16().collect();
    unsafe {
        let desktop = FindWindowW(class.as_ptr(), std::ptr::null());
        if !desktop.is_null() && GetWindow(hwnd, GW_OWNER) != desktop {
            SetWindowLongPtrW(hwnd, GWLP_HWNDPARENT, desktop as isize);
        }
    }
}

#[cfg(not(windows))]
fn attach_to_desktop(_: &tauri::WebviewWindow) {}

/// The desktop's window is a new one after Explorer restarts, so the widgets
/// are attached again when that happens.
fn keep_widgets_on_desktop(app: AppHandle) {
    std::thread::spawn(move || loop {
        std::thread::sleep(std::time::Duration::from_secs(5));
        for (label, w) in app.webview_windows() {
            if label.starts_with("widget-") {
                attach_to_desktop(&w);
            }
        }
    });
}

fn open_widget_window(app: &AppHandle, spec: &WidgetSpec, nth: usize) -> tauri::Result<()> {
    let label = widget_label(&spec.id);
    if let Some(w) = app.get_webview_window(&label) {
        let _ = w.show();
        return Ok(());
    }
    let mut url = format!("widget.html?id={}&kind={}", query_value(&spec.id), query_value(&spec.kind));
    if let Some(p) = &spec.path {
        url.push_str("&path=");
        url.push_str(&query_value(p));
    }
    let title = match spec.kind.as_str() {
        "health" => "DiskTree disk health".to_string(),
        "folder" | "drive" => format!("DiskTree: {}", spec.path.as_deref().unwrap_or("folder")),
        "cleanup" => "DiskTree space to free".to_string(),
        "largest" => "DiskTree biggest files".to_string(),
        "trend" => "DiskTree filling up".to_string(),
        "ask" => "Ask DiskTree".to_string(),
        _ => "DiskTree drives".to_string(),
    };
    let w = tauri::WebviewWindowBuilder::new(app, &label, tauri::WebviewUrl::App(url.into()))
        .title(title)
        .inner_size(WIDGET_W, WIDGET_H)
        .decorations(false)
        // A desktop widget: it sits on the desktop behind every app window,
        // and stays there even when clicked (Windows keeps it at the bottom).
        .always_on_bottom(true)
        .skip_taskbar(true)
        .resizable(false)
        .maximizable(false)
        .minimizable(false)
        .visible(false)
        .build()?;
    let _ = w.set_theme(Some(tauri::Theme::Dark));
    match (spec.x, spec.y) {
        (Some(x), Some(y)) => { let _ = w.set_position(tauri::LogicalPosition::new(x, y)); }
        _ => {
            // New widgets stack down the right edge of the main screen
            if let Ok(Some(m)) = w.primary_monitor() {
                let scale = m.scale_factor();
                let area = m.work_area();
                let (aw, ah) = (area.size.width as f64 / scale, area.size.height as f64 / scale);
                // ...and start another column when one is full
                let rows = (((ah - 16.0) / (WIDGET_H + 12.0)) as usize).max(1);
                let (col, row) = ((nth / rows) as f64, (nth % rows) as f64);
                let x = area.position.x as f64 / scale + aw - (WIDGET_W + 16.0) * (col + 1.0);
                let y = area.position.y as f64 / scale + 16.0 + row * (WIDGET_H + 12.0);
                let _ = w.set_position(tauri::LogicalPosition::new(x, y));
            }
        }
    }
    // Remember where the user drags it
    let handle = app.clone();
    let id = spec.id.clone();
    let win = w.clone();
    w.on_window_event(move |e| {
        if let tauri::WindowEvent::Moved(pos) = e {
            let scale = win.scale_factor().unwrap_or(1.0);
            let (x, y) = (pos.x as f64 / scale, pos.y as f64 / scale);
            update_widgets(&handle, |list| {
                if let Some(s) = list.iter_mut().find(|s| s.id == id) {
                    s.x = Some(x);
                    s.y = Some(y);
                }
            });
        }
    });
    attach_to_desktop(&w);
    let _ = w.show();
    Ok(())
}

fn close_widget_window(app: &AppHandle, id: &str) {
    if let Some(w) = app.get_webview_window(&widget_label(id)) {
        let _ = w.close();
    }
}

fn widgets_changed(app: &AppHandle) {
    let _ = app.emit("widget-changed", load_widgets(app).iter().any(|w| w.id == "drives"));
}

/// The desktop widgets, in the order they were added.
#[tauri::command]
fn widgets_list(app: AppHandle) -> Vec<WidgetSpec> {
    load_widgets(&app)
}

/// Adds a widget and opens it. `path` is the folder for a folder widget.
///
/// Async on purpose: a synchronous command runs on the main thread, and
/// building a window there blocks Windows' event loop, leaving the new
/// window blank and frozen.
#[tauri::command]
async fn widget_add(app: AppHandle, kind: String, path: Option<String>) -> Result<WidgetSpec, String> {
    add_widget(&app, kind, path)
}

fn add_widget(app: &AppHandle, kind: String, path: Option<String>) -> Result<WidgetSpec, String> {
    if !WIDGET_KINDS.contains(&kind.as_str()) {
        return Err(format!("Unknown kind of widget: {kind}"));
    }
    let path = match kind.as_str() {
        "folder" | "drive" => {
            let p = path.filter(|p| !p.trim().is_empty()).ok_or("Choose a folder to watch.")?;
            if !std::path::Path::new(&p).is_dir() {
                return Err(format!("No such folder: {p}"));
            }
            Some(p)
        }
        _ => None,
    };
    // Any number of folders, one ring per drive, and one of everything else
    let id = match kind.as_str() {
        "drive" => format!("drive-{}", path.as_deref().unwrap_or("").chars().filter(|c| c.is_ascii_alphanumeric()).collect::<String>().to_lowercase()),
        "folder" => format!("folder-{}", std::time::SystemTime::now().duration_since(std::time::UNIX_EPOCH).map(|d| d.as_millis()).unwrap_or(0)),
        k => k.to_string(),
    };
    let spec = WidgetSpec { id: id.clone(), kind, path, x: None, y: None };
    let list = update_widgets(app, |list| {
        if !list.iter().any(|w| w.id == id) {
            list.push(spec.clone());
        }
    });
    let nth = list.iter().position(|w| w.id == id).unwrap_or(0);
    let spec = list.into_iter().find(|w| w.id == id).unwrap_or(spec);
    open_widget_window(app, &spec, nth).map_err(|e| e.to_string())?;
    widgets_changed(app);
    Ok(spec)
}

/// Closes a widget and forgets it.
#[tauri::command]
async fn widget_remove(app: AppHandle, id: String) {
    remove_widget(&app, &id);
}

fn remove_widget(app: &AppHandle, id: &str) {
    close_widget_window(app, id);
    update_widgets(app, |list| list.retain(|w| w.id != id));
    widgets_changed(app);
}

/// Opens or closes the drive widget (`open` = None toggles). Returns whether it is open.
#[tauri::command]
async fn toggle_widget(app: AppHandle, open: Option<bool>) -> Result<bool, String> {
    toggle_drives_widget(&app, open)
}

fn toggle_drives_widget(app: &AppHandle, open: Option<bool>) -> Result<bool, String> {
    let is_open = load_widgets(app).iter().any(|w| w.id == "drives");
    let want = open.unwrap_or(!is_open);
    if want {
        add_widget(app, "drives".into(), None)?;
    } else {
        remove_widget(app, "drives");
    }
    Ok(want)
}

#[tauri::command]
fn widget_open(app: AppHandle) -> bool {
    load_widgets(&app).iter().any(|w| w.id == "drives")
}

/// Brings the main window forward, on `view` if given (the widget uses this).
#[tauri::command]
fn show_main_window(app: AppHandle, view: Option<String>, question: Option<String>) {
    show_main(&app);
    if let Some(q) = question {
        let _ = app.emit_to("main", "ask", q);
    }
    if let Some(v) = view {
        let _ = app.emit_to("main", "go", v);
    }
}

// ── Connect your AI (MCP) ────────────────────────────────────────
// `disktree-engine mcp` is a read-only MCP server. These commands tell the
// UI how to add it to an AI app, and add it to Claude Desktop's config on
// request (keeping a backup of the file first).

#[derive(Serialize)]
struct AiConnect {
    /// The program an AI app starts, with `mcp` as its argument
    engine: String,
    claude_desktop: Option<ClaudeDesktop>,
}

#[derive(Serialize)]
struct ClaudeDesktop {
    config: String,
    connected: bool,
}

/// Claude Desktop's config file, where it exists: the regular install, or
/// the Microsoft Store install's own copy of %APPDATA%.
fn claude_desktop_config() -> Option<PathBuf> {
    let mut dirs: Vec<PathBuf> = Vec::new();
    if let Some(local) = std::env::var_os("LOCALAPPDATA") {
        if let Ok(rd) = std::fs::read_dir(PathBuf::from(local).join("Packages")) {
            for e in rd.flatten() {
                if e.file_name().to_string_lossy().starts_with("Claude_") {
                    dirs.push(e.path().join("LocalCache").join("Roaming").join("Claude"));
                }
            }
        }
    }
    if let Some(roaming) = std::env::var_os("APPDATA") {
        dirs.push(PathBuf::from(roaming).join("Claude"));
    }
    dirs.into_iter().find(|d| d.is_dir()).map(|d| d.join("claude_desktop_config.json"))
}

fn read_json_file(p: &std::path::Path) -> Result<serde_json::Value, String> {
    match std::fs::read_to_string(p) {
        Ok(text) if text.trim().is_empty() => Ok(serde_json::json!({})),
        Ok(text) => serde_json::from_str(&text).map_err(|_| {
            format!("{} isn't valid JSON, so DiskTree left it alone. Fix or remove it, then try again.", p.display())
        }),
        Err(e) if e.kind() == std::io::ErrorKind::NotFound => Ok(serde_json::json!({})),
        Err(e) => Err(e.to_string()),
    }
}

fn claude_connected(cfg: &serde_json::Value) -> bool {
    cfg.get("mcpServers").and_then(|m| m.get("disktree")).is_some()
}

/// True for the Microsoft Store (MSIX) install.
#[cfg(windows)]
fn is_store_app() -> bool {
    use windows_sys::Win32::Foundation::APPMODEL_ERROR_NO_PACKAGE;
    use windows_sys::Win32::Storage::Packaging::Appx::GetCurrentPackageFullName;
    let mut len = 0u32;
    unsafe { GetCurrentPackageFullName(&mut len, std::ptr::null_mut()) != APPMODEL_ERROR_NO_PACKAGE }
}

#[cfg(not(windows))]
fn is_store_app() -> bool {
    false
}

/// The command an AI app should run. A Microsoft Store (MSIX) install lives
/// in WindowsApps, where other apps can't start its files directly, so it
/// uses the package's `disktree.exe` alias instead.
fn mcp_command() -> Result<String, String> {
    let exe = std::env::current_exe().map_err(|e| e.to_string())?;
    if is_store_app() || exe.to_string_lossy().to_ascii_lowercase().contains("\\windowsapps\\") {
        if let Some(local) = std::env::var_os("LOCALAPPDATA") {
            let alias = PathBuf::from(local).join("Microsoft").join("WindowsApps").join("disktree.exe");
            return Ok(alias.display().to_string());
        }
    }
    Ok(engine_path()?.display().to_string())
}

#[tauri::command]
fn ai_connect_info() -> Result<AiConnect, String> {
    let engine = mcp_command()?;
    let claude_desktop = claude_desktop_config().map(|p| ClaudeDesktop {
        connected: read_json_file(&p).map(|c| claude_connected(&c)).unwrap_or(false),
        config: p.display().to_string(),
    });
    Ok(AiConnect { engine, claude_desktop })
}

/// Adds DiskTree to Claude Desktop's MCP servers, or takes it out.
#[tauri::command]
fn connect_claude_desktop(connect: bool) -> Result<bool, String> {
    let path = claude_desktop_config().ok_or("Claude Desktop doesn't seem to be installed.")?;
    // Windows lets a Store app change another app's existing settings file, but
    // keeps a new file private to the Store app, where Claude would never see it
    if connect && is_store_app() && !path.exists() {
        return Err("Claude Desktop has no settings file yet. In Claude Desktop open Settings > Developer > Edit Config once, then try again here.".into());
    }
    let mut cfg = read_json_file(&path)?;
    if !cfg.is_object() {
        return Err(format!("{} isn't a JSON object, so DiskTree left it alone.", path.display()));
    }
    if path.exists() {
        let _ = std::fs::copy(&path, path.with_extension("json.disktree-backup"));
    }
    let obj = cfg.as_object_mut().unwrap();
    if connect {
        let engine = mcp_command()?;
        let servers = obj.entry("mcpServers").or_insert_with(|| serde_json::json!({}));
        if !servers.is_object() {
            return Err("Its mcpServers entry isn't an object, so DiskTree left the file alone.".into());
        }
        servers.as_object_mut().unwrap().insert(
            "disktree".into(),
            serde_json::json!({ "command": engine, "args": ["mcp"] }),
        );
    } else if let Some(servers) = obj.get_mut("mcpServers").and_then(|m| m.as_object_mut()) {
        servers.remove("disktree");
    }
    let text = serde_json::to_string_pretty(&cfg).map_err(|e| e.to_string())?;
    std::fs::write(&path, text).map_err(|e| e.to_string())?;
    Ok(connect)
}

/// Shrinks the main window to fit the screen it opens on. The configured
/// 1280x760 is taller than a 1080p laptop screen at 150% scaling (about
/// 1280x720 usable), which left the bottom of the window off-screen.
fn fit_to_screen(w: &tauri::WebviewWindow) {
    let Ok(Some(monitor)) = w.current_monitor().or_else(|_| w.primary_monitor()) else { return };
    let area = monitor.work_area();
    let (aw, ah) = (area.size.width as f64, area.size.height as f64);
    let Ok(size) = w.outer_size() else { return };
    let (cw, ch) = (size.width as f64, size.height as f64);
    if cw <= aw * 0.96 && ch <= ah * 0.96 {
        return;
    }
    let width = cw.min(aw * 0.94).round();
    let height = ch.min(ah * 0.94).round();
    let _ = w.set_size(tauri::PhysicalSize::new(width as u32, height as u32));
    let x = area.position.x as f64 + (aw - width) / 2.0;
    let y = area.position.y as f64 + (ah - height) / 2.0;
    let _ = w.set_position(tauri::PhysicalPosition::new(x.round() as i32, y.round() as i32));
}

fn show_main(app: &AppHandle) {
    if let Some(w) = app.get_webview_window("main") {
        let _ = w.unminimize();
        let _ = w.show();
        let _ = w.set_focus();
    }
}

#[cfg_attr(mobile, tauri::mobile_entry_point)]
pub fn run() {
    let engine: SharedEngine = Arc::new(Engine::default());
    let ai_state: ai::SharedAi = Default::default();
    ai::start_idle_watch(ai_state.clone());

    let launch = parse_args();
    // Started by "Restart as administrator": let the old window close first,
    // or the single-instance check would hand this launch back to it
    #[cfg(windows)]
    if let Some(pid) = launch.wait_pid {
        win::wait_for_exit(pid, 15_000);
    }

    let app = tauri::Builder::default()
        .plugin(tauri_plugin_single_instance::init(|app, _args, _cwd| show_main(app)))
        .plugin(tauri_plugin_dialog::init())
        .plugin(tauri_plugin_opener::init())
        .plugin(tauri_plugin_notification::init())
        .manage(engine.clone())
        .manage(ai_state.clone())
        .manage(StartupScan(Mutex::new(launch.rescan)))
        .invoke_handler(tauri::generate_handler![
            engine_info,
            restart_engine,
            restart_as_admin,
            take_startup_scan,
            glass_mode,
            app_version,
            toggle_widget,
            widget_open,
            widgets_list,
            widget_add,
            widget_remove,
            show_main_window,
            ai_connect_info,
            connect_claude_desktop,
            ai::ai_status,
            ai::ai_download,
            ai::ai_cancel_download,
            ai::ai_remove,
            ai::ai_start,
            ai::ai_stop,
            ai::ai_touch
        ])
        .setup(move |app| {
            let handle = app.handle().clone();
            start_engine(&handle, engine.clone());

            if let Some(w) = app.get_webview_window("main") {
                fit_to_screen(&w);
                // With widgets on the desktop, closing the window keeps DiskTree
                // in the tray so the widgets go on working and can open it again
                let (win, app) = (w.clone(), handle.clone());
                w.on_window_event(move |e| {
                    if let tauri::WindowEvent::CloseRequested { api, .. } = e {
                        if !load_widgets(&app).is_empty() {
                            api.prevent_close();
                            let _ = win.hide();
                        }
                    }
                });
                let _ = w.set_theme(Some(tauri::Theme::Dark));
                if mica_supported() {
                    use tauri::window::{Effect, EffectState, EffectsBuilder};
                    let _ = w.set_effects(
                        EffectsBuilder::new().effect(Effect::Mica).state(EffectState::Active).build(),
                    );
                }
            }

            let open = MenuItem::with_id(app, "open", "Open DiskTree", true, None::<&str>)?;
            let widget = MenuItem::with_id(app, "widget", "Drive widget", true, None::<&str>)?;
            let quit = MenuItem::with_id(app, "quit", "Quit", true, None::<&str>)?;
            let menu = Menu::with_items(app, &[&open, &widget, &quit])?;
            TrayIconBuilder::with_id("main")
                .icon(app.default_window_icon().cloned().expect("app icon"))
                .tooltip("DiskTree")
                .menu(&menu)
                .show_menu_on_left_click(false)
                .on_menu_event(|app, ev| match ev.id().as_ref() {
                    "open" => show_main(app),
                    "widget" => {
                        // Not on this thread: building a window here would freeze it
                        let app = app.clone();
                        std::thread::spawn(move || { let _ = toggle_drives_widget(&app, None); });
                    }
                    "quit" => app.exit(0),
                    _ => {}
                })
                .on_tray_icon_event(|tray, ev| {
                    if let TrayIconEvent::Click {
                        button: MouseButton::Left,
                        button_state: MouseButtonState::Up,
                        ..
                    } = ev
                    {
                        show_main(tray.app_handle());
                    }
                })
                .build(app)?;

            // Bring back the widgets that were open when DiskTree last closed
            for (i, spec) in load_widgets(&handle).iter().enumerate() {
                let _ = open_widget_window(&handle, spec, i);
            }
            keep_widgets_on_desktop(handle.clone());
            Ok(())
        })
        .build(tauri::generate_context!())
        .expect("error while building DiskTree");

    app.run(|handle, event| {
        if let RunEvent::Exit = event {
            ai::shutdown(&handle.state::<ai::SharedAi>());
            stop_engine(&handle.state::<SharedEngine>());
        }
    });
}
