// Bridges to the Tauri shell. In a plain browser (tests, dev without Tauri)
// the engine address comes from the URL: /?port=1234&token=abc

import { Api } from "./api";

export const isTauri = typeof window !== "undefined" && "__TAURI_INTERNALS__" in window;

interface EngineInfo { port: number; token: string; pid: number }

async function invoke<T>(cmd: string, args?: Record<string, unknown>): Promise<T> {
  const core = await import("@tauri-apps/api/core");
  return core.invoke<T>(cmd, args);
}

export async function connectEngine(): Promise<Api> {
  if (isTauri) {
    const info = await invoke<EngineInfo>("engine_info");
    return new Api(`http://127.0.0.1:${info.port}`, info.token);
  }
  const q = new URLSearchParams(window.location.search);
  const port = q.get("port");
  if (!port) throw new Error("Open this page from the DiskTree app, or add ?port=…&token=… to the address.");
  return new Api(`http://127.0.0.1:${port}`, q.get("token") ?? "");
}

export async function restartEngine(): Promise<void> {
  if (isTauri) await invoke("restart_engine");
}

/** True where "Restart as administrator" can work (the Windows desktop app). */
export const canElevate = isTauri && typeof navigator !== "undefined" && /Windows/i.test(navigator.userAgent);

/**
 * Restarts DiskTree with administrator rights (Windows asks first) and
 * rescans `rescan` once it is back. Resolves "cancelled" if the user says no;
 * otherwise this window closes.
 */
export async function restartAsAdmin(rescan?: string): Promise<"cancelled" | "restarting"> {
  if (!isTauri) throw new Error("Restarting as administrator works in the DiskTree app only.");
  try {
    await invoke("restart_as_admin", { rescan: rescan ?? null });
    return "restarting";
  } catch (e) {
    if (String(e) === "cancelled") return "cancelled";
    throw new Error(String(e));
  }
}

/** Folder to rescan right after a restart as administrator, if any. */
export async function takeStartupScan(): Promise<string | null> {
  if (!isTauri) return null;
  try { return await invoke<string | null>("take_startup_scan"); } catch { return null; }
}

export async function glassMode(): Promise<"mica" | "opaque"> {
  if (!isTauri) return "opaque";
  try { return await invoke<"mica" | "opaque">("glass_mode"); } catch { return "opaque"; }
}

export async function appVersion(): Promise<string> {
  if (!isTauri) return __APP_VERSION__;
  try { return await invoke<string>("app_version"); } catch { return __APP_VERSION__; }
}

/** Native folder picker; null when cancelled or unavailable. */
export async function pickFolder(title = "Choose a folder to scan"): Promise<string | null> {
  if (!isTauri) return null;
  const { open } = await import("@tauri-apps/plugin-dialog");
  const r = await open({ directory: true, multiple: false, title });
  return typeof r === "string" ? r : null;
}

export async function openExternal(url: string): Promise<void> {
  if (isTauri) {
    const { openUrl } = await import("@tauri-apps/plugin-opener");
    await openUrl(url);
  } else {
    window.open(url, "_blank", "noopener");
  }
}

/** Native desktop notification (asks for permission the first time). */
export async function notifyDesktop(title: string, body: string): Promise<void> {
  try {
    if (isTauri) {
      const n = await import("@tauri-apps/plugin-notification");
      let ok = await n.isPermissionGranted();
      if (!ok) ok = (await n.requestPermission()) === "granted";
      if (ok) n.sendNotification({ title, body });
    } else if (typeof Notification !== "undefined" && Notification.permission === "granted") {
      new Notification(title, { body });
    }
  } catch { /* notifications are best effort */ }
}

// ── Desktop widget ──

/** Opens or closes the drive widget. Resolves whether it is now open. */
export async function toggleWidget(open?: boolean): Promise<boolean> {
  if (!isTauri) return false;
  try { return await invoke<boolean>("toggle_widget", { open: open ?? null }); } catch { return false; }
}

export type WidgetKind = "drives" | "drive" | "health" | "folder" | "cleanup" | "largest" | "trend" | "ask";
export interface WidgetSpec { id: string; kind: WidgetKind; path?: string }

/** Every desktop widget (empty outside the desktop app). */
export async function widgetsList(): Promise<WidgetSpec[]> {
  if (!isTauri) return [];
  const { invoke } = await import("@tauri-apps/api/core");
  return invoke<WidgetSpec[]>("widgets_list");
}

/** Adds a desktop widget and opens it. */
export async function widgetAdd(kind: WidgetSpec["kind"], path?: string): Promise<WidgetSpec> {
  const { invoke } = await import("@tauri-apps/api/core");
  return invoke<WidgetSpec>("widget_add", { kind, path: path ?? null });
}

/** Closes a desktop widget and forgets it. */
export async function widgetRemove(id: string): Promise<void> {
  if (!isTauri) return;
  const { invoke } = await import("@tauri-apps/api/core");
  await invoke("widget_remove", { id });
}

export async function widgetOpen(): Promise<boolean> {
  if (!isTauri) return false;
  try { return await invoke<boolean>("widget_open"); } catch { return false; }
}

/** Brings the main DiskTree window to the front, optionally on a page or with a question for the AI. */
export async function showMainWindow(view?: string, question?: string): Promise<void> {
  if (!isTauri) return;
  try { await invoke("show_main_window", { view: view ?? null, question: question ?? null }); } catch { /* main window gone */ }
}

/** Moves the widget while the mouse is held on its title. */
export async function startWindowDrag(): Promise<void> {
  if (!isTauri) return;
  try {
    const { getCurrentWindow } = await import("@tauri-apps/api/window");
    await getCurrentWindow().startDragging();
  } catch { /* not draggable here */ }
}

// ── Connect your AI (MCP) ──

export interface AiConnectInfo {
  /** The program an AI app starts, with "mcp" as its argument. */
  engine: string;
  claude_desktop: { config: string; connected: boolean } | null;
}

export async function aiConnectInfo(): Promise<AiConnectInfo | null> {
  if (!isTauri) return null;
  try { return await invoke<AiConnectInfo>("ai_connect_info"); } catch { return null; }
}

/** Adds DiskTree to Claude Desktop's connectors, or removes it. Throws with a readable message. */
export async function connectClaudeDesktop(connect: boolean): Promise<boolean> {
  try { return await invoke<boolean>("connect_claude_desktop", { connect }); }
  catch (e) { throw new Error(String(e)); }
}

/** Full screen for the main window (Atlas). Returns whether it is now full screen. */
export async function toggleFullscreen(): Promise<boolean> {
  if (!isTauri) {
    if (document.fullscreenElement) { await document.exitFullscreen().catch(() => {}); return false; }
    await document.documentElement.requestFullscreen().catch(() => {});
    return !!document.fullscreenElement;
  }
  const { getCurrentWindow } = await import("@tauri-apps/api/window");
  const w = getCurrentWindow();
  const on = !(await w.isFullscreen());
  await w.setFullscreen(on);
  return on;
}

export async function exitFullscreen(): Promise<void> {
  if (!isTauri) { if (document.fullscreenElement) await document.exitFullscreen().catch(() => {}); return; }
  const { getCurrentWindow } = await import("@tauri-apps/api/window");
  const w = getCurrentWindow();
  if (await w.isFullscreen()) await w.setFullscreen(false);
}
