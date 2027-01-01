import { useCallback, useEffect, useState, type ReactNode } from "react";
import type { Api } from "./lib/api";
import { appVersion, connectEngine, glassMode, isTauri, notifyDesktop, openExternal, restartEngine } from "./lib/platform";
import type { DriveAlert } from "./lib/types";
import { checkForUpdate, type UpdateInfo } from "./lib/update";
import { formatAgo, formatBytes, middleEllipsis } from "./lib/format";
import { AppProvider, useApp, type View } from "./state";
import { Loading, Toast } from "./components/common";
import {
  IconBroom, IconCamera, IconChevron, IconClose, IconCopy, IconFlow, IconHistory, IconHome, IconOverview, IconSearch, IconShield,
  IconAtlas, IconGraph, IconPanels, IconPlug, IconSpark, IconWidget, IconSunburst, IconTrend, IconWarn,
} from "./components/Icons";
import { setPendingQuestion } from "./lib/pendingQuestion";
import { ScanOverlay } from "./components/ScanOverlay";
import { HomeView } from "./views/Home";
import { OverviewView } from "./views/Overview";
import { ExploreView } from "./views/Explore";
import { FlowView } from "./views/Flow";
import { SearchView } from "./views/Search";
import { SnapshotsView } from "./views/Snapshots";
import { CleanupView } from "./views/Cleanup";
import { DuplicatesView } from "./views/Duplicates";
import { TrendsView } from "./views/Trends";
import { ActivityView } from "./views/Activity";
import { GraphView } from "./views/Graph";
import { AtlasView, openAtlas } from "./views/Atlas";
import { ConnectView } from "./views/Connect";
import { AskView } from "./views/Ask";
import { HealthView } from "./views/Health";
import { WidgetsView } from "./views/Widgets";
import logoUrl from "./assets/logo.svg";

type Conn = { state: "connecting" } | { state: "ready"; api: Api } | { state: "failed"; message: string };

export default function App() {
  const [conn, setConn] = useState<Conn>({ state: "connecting" });
  const [toast, setToast] = useState<{ message: string; error?: boolean } | null>(null);
  const [version, setVersion] = useState("");

  const connect = useCallback(async () => {
    setConn({ state: "connecting" });
    try {
      const api = await connectEngine();
      await api.health();
      setConn({ state: "ready", api });
    } catch (e: any) {
      setConn({ state: "failed", message: e?.message ?? String(e) });
    }
  }, []);

  useEffect(() => {
    glassMode().then((m) => document.documentElement.setAttribute("data-glass", m));
    appVersion().then(setVersion);
    connect();
  }, [connect]);

  const notify = useCallback((message: string, error?: boolean) => setToast({ message, error }), []);
  const clearToast = useCallback(() => setToast(null), []);

  return (
    <>
      {conn.state === "ready" ? (
        <AppProvider api={conn.api} notify={notify}>
          <Shell version={version} />
        </AppProvider>
      ) : (
        <div className="overlay" style={{ background: "transparent", backdropFilter: "none" }}>
          <div className="glass dialog" style={{ textAlign: "center" }}>
            <img src={logoUrl} alt="" width={56} height={56} style={{ borderRadius: 14 }} />
            {conn.state === "connecting" ? (
              <Loading text="Starting the DiskTree engine…" />
            ) : (
              <>
                <h2 style={{ marginTop: 14 }}>The engine could not start</h2>
                <p className="muted selectable" style={{ marginTop: 10 }}>{conn.message}</p>
                <div className="dialog-foot" style={{ justifyContent: "center" }}>
                  <button className="btn primary" onClick={async () => { await restartEngine(); connect(); }}>
                    Try again
                  </button>
                </div>
              </>
            )}
          </div>
        </div>
      )}
      {toast && <Toast message={toast.message} error={toast.error} onDone={clearToast} />}
    </>
  );
}

const NAV: { view: View; title: string; icon: ReactNode; needsScan: boolean; more?: boolean }[] = [
  { view: "home", title: "Home", icon: <IconHome />, needsScan: false },
  { view: "overview", title: "Overview", icon: <IconOverview />, needsScan: true },
  { view: "explore", title: "Explore", icon: <IconSunburst />, needsScan: true },
  { view: "atlas", title: "Atlas", icon: <IconAtlas />, needsScan: false },
  { view: "search", title: "Search", icon: <IconSearch />, needsScan: true },
  { view: "cleanup", title: "Clean up", icon: <IconBroom />, needsScan: true },
  { view: "duplicates", title: "Duplicates", icon: <IconCopy />, needsScan: true },
  { view: "activity", title: "Activity", icon: <IconHistory />, needsScan: false },
  // Everything below is one click away, under "More tools"
  { view: "health", title: "Disk health", icon: <IconWidget />, needsScan: false, more: true },
  { view: "trends", title: "Trends", icon: <IconTrend />, needsScan: false, more: true },
  { view: "snapshots", title: "Snapshots", icon: <IconCamera />, needsScan: false, more: true },
  { view: "flow", title: "Path flow", icon: <IconFlow />, needsScan: true, more: true },
  { view: "graph", title: "Knowledge graph", icon: <IconGraph />, needsScan: false, more: true },
  { view: "widgets", title: "Widgets", icon: <IconPanels />, needsScan: false, more: true },
  { view: "connect", title: "Connect your AI", icon: <IconPlug />, needsScan: false, more: true },
];

function Shell({ version }: { version: string }) {
  const { view, go, result, status, online, elevated } = useApp();
  const [update, setUpdate] = useState<UpdateInfo | null>(null);
  const [updateDismissed, setUpdateDismissed] = useState(false);
  const [more, setMore] = useState(false);
  const [asked, setAsked] = useState(0); // a new question from a widget reopens the Ask page
  const alerts = useLowSpaceAlerts();
  const [alertsDismissed, setAlertsDismissed] = useState("");
  const alertKey = alerts.map((a) => a.drive + a.level).join(",");
  const [collapsed, setCollapsed] = useState(() => {
    try { return localStorage.getItem("disktree.sidebar") === "collapsed"; } catch { return false; }
  });
  const toggleCollapsed = () => setCollapsed((c) => {
    try { localStorage.setItem("disktree.sidebar", c ? "open" : "collapsed"); } catch { /* storage off */ }
    return !c;
  });

  // The widgets and the tray can open pages here
  useEffect(() => {
    if (!isTauri) return;
    let off: (() => void)[] = [];
    import("@tauri-apps/api/event").then(async ({ listen }) => {
      off.push(await listen<string>("go", (e) => go(e.payload as View)));
      off.push(await listen<string>("ask", (e) => { setPendingQuestion(e.payload); setAsked((n) => n + 1); go("ask"); }));
    });
    return () => off.forEach((f) => f());
  }, [go]);

  // Ctrl+K (or Ctrl+/) asks DiskTree from anywhere
  useEffect(() => {
    const onKey = (e: KeyboardEvent) => {
      if ((e.ctrlKey || e.metaKey) && (e.key === "k" || e.key === "K" || e.key === "/")) {
        e.preventDefault();
        go("ask");
      } else if ((e.ctrlKey || e.metaKey) && (e.key === "m" || e.key === "M") && view !== "atlas") {
        // Ctrl+M opens the Atlas (the map) from anywhere
        e.preventDefault();
        openAtlas(go, view);
      }
    };
    window.addEventListener("keydown", onKey);
    return () => window.removeEventListener("keydown", onKey);
  }, [go, view]);

  useEffect(() => {
    if (version) checkForUpdate(version).then(setUpdate);
  }, [version]);

  // Keep the user on a page that has data
  useEffect(() => {
    if (!result && NAV.find((n) => n.view === view)?.needsScan) go("home");
  }, [result, view, go]);

  const running = !!status?.running;
  // Keep the page you're on visible in the menu
  useEffect(() => { document.querySelector(".nav-item.active")?.scrollIntoView({ block: "nearest" }); }, [view]);

  const inMore = !!NAV.find((n) => n.view === view)?.more;
  const moreOpen = more || inMore;
  const navItem = (n: (typeof NAV)[number]) => {
    const disabled = n.needsScan && !result;
    return (
      <button key={n.view} className={"nav-item" + (view === n.view ? " active" : "") + (n.more ? " sub" : "")}
        onClick={() => (n.view === "atlas" ? openAtlas(go, view) : go(n.view))}
        disabled={disabled}
        title={disabled ? `${n.title}: scan a drive or folder first` : collapsed ? n.title : undefined}
        aria-current={view === n.view ? "page" : undefined}>
        <span className="nav-icon">{n.icon}</span>
        <span className="nav-title">{n.title}</span>
      </button>
    );
  };

  // The Atlas takes the whole window
  if (view === "atlas") {
    return (
      <div className="atlas-root">
        <AtlasView />
        {running && <ScanOverlay />}
      </div>
    );
  }

  return (
    <div className={"app" + (collapsed ? " collapsed" : "")}>
      <aside className="sidebar" aria-label="Navigation">
        <div className="brand">
          <img src={logoUrl} alt="" />
          <div className="brand-text">
            <div className="brand-name">DiskTree</div>
            <div className="brand-sub" title={version ? `Version ${version}` : undefined}>
              {version ? `Version ${version}` : "Storage intelligence"}
            </div>
          </div>
          <button className="collapse-btn" onClick={toggleCollapsed}
            aria-label={collapsed ? "Expand the menu" : "Collapse the menu"} title={collapsed ? "Expand the menu" : "Collapse the menu"}>
            <IconChevron />
          </button>
        </div>

        <button className={"ask-btn" + (view === "ask" ? " active" : "")} onClick={() => go("ask")}
          title="Ask DiskTree (Ctrl+K)" aria-current={view === "ask" ? "page" : undefined}>
          <IconSpark />
          <span className="ask-btn-text">Ask DiskTree</span>
          <kbd>Ctrl K</kbd>
        </button>

        <nav className="nav-scroll">
          {NAV.filter((n) => !n.more).map(navItem)}
          <button className="nav-item nav-more" onClick={() => setMore((m) => !m)} aria-expanded={moreOpen} disabled={inMore}
            title={collapsed ? "More tools" : undefined}>
            <span className="nav-icon"><IconChevron /></span>
            <span className="nav-title">More tools</span>
          </button>
          {moreOpen && NAV.filter((n) => n.more).map(navItem)}
        </nav>

        <div className="sidebar-foot">
          {!online ? (
            <div className="engine-state" role="status" style={{ color: "var(--bad)" }}>
              <span className="dot bad" /><span className="foot-text">Engine not responding</span>
            </div>
          ) : result ? (
            <button className="foot-scan" onClick={() => go("overview")} title={`${result.scan_path}: open the results`}>
              <span className="dot ok" />
              <span className="foot-text">
                <span className="foot-path ellipsis">{middleEllipsis(result.scan_path, 24)}</span>
                <span className="foot-meta">
                  {formatAgo(result.finished_at)}
                  {result.volume ? ` · ${formatBytes(result.volume.free)} free` : ""}
                </span>
              </span>
            </button>
          ) : (
            <div className="engine-state"><span className="dot" /><span className="foot-text">Nothing scanned yet</span></div>
          )}
          {elevated && (
            <div className="admin-badge" title="Scans can read folders only administrators can open, and use instant scans">
              <IconShield /> <span className="foot-text">Administrator</span>
            </div>
          )}
        </div>
      </aside>

      <main className="main">
        {update && !updateDismissed && (
          <div className="banner" style={{ margin: "0 6px 10px" }}>
            <IconWarn style={{ width: 18, height: 18, color: "var(--accent)" }} />
            <span className="grow">DiskTree {update.version} is available. You have {version}.</span>
            <button className="btn small primary" onClick={() => openExternal(update.url)}>Download</button>
            <button className="btn ghost small icon" aria-label="Dismiss" onClick={() => setUpdateDismissed(true)}>
              <IconClose />
            </button>
          </div>
        )}
        {alerts.length > 0 && alertsDismissed !== alertKey && (
          <div className={"banner" + (alerts.some((a) => a.level === "critical") ? " error" : "")} style={{ margin: "0 6px 10px" }} role="alert">
            <IconWarn style={{ width: 18, height: 18, color: "var(--red)" }} />
            <span className="grow">{alerts.map((a) => a.message).join(" ")}</span>
            {result && <button className="btn small" onClick={() => go("cleanup")}>Free up space</button>}
            <button className="btn small" onClick={() => go("trends")}>Trends</button>
            <button className="btn ghost small icon" aria-label="Dismiss" onClick={() => setAlertsDismissed(alertKey)}>
              <IconClose />
            </button>
          </div>
        )}
        <div className="view" key={view}>
        {view === "home" && <HomeView />}
        {view === "overview" && result && <OverviewView />}
        {view === "explore" && result && <ExploreView />}
        {view === "flow" && result && <FlowView />}
        {view === "search" && result && <SearchView />}
        {view === "graph" && <GraphView />}
        {view === "snapshots" && <SnapshotsView />}
        {view === "cleanup" && result && <CleanupView />}
        {view === "duplicates" && result && <DuplicatesView />}
        {view === "trends" && <TrendsView />}
        {view === "activity" && <ActivityView />}
        {view === "connect" && <ConnectView />}
        {view === "ask" && <AskView key={asked} />}
        {view === "health" && <HealthView />}
        {view === "widgets" && <WidgetsView />}
        </div>
      </main>

      {running && <ScanOverlay />}
    </div>
  );
}

/**
 * Checks for nearly full drives every 10 minutes. Each new or worse alert
 * also becomes a desktop notification, at most once a day per drive and level.
 */
function useLowSpaceAlerts(): DriveAlert[] {
  const { api, actionsGen, generation } = useApp();
  const [alerts, setAlerts] = useState<DriveAlert[]>([]);

  useEffect(() => {
    let live = true;
    const check = async () => {
      try {
        const list = await api.alerts();
        if (!live) return;
        setAlerts(list);
        const day = new Date().toISOString().slice(0, 10);
        for (const a of list) {
          const key = `disktree.alerted.${a.drive}.${a.level}`;
          let last: string | null = null;
          try { last = localStorage.getItem(key); } catch { /* storage off */ }
          if (last === day) continue;
          try { localStorage.setItem(key, day); } catch { /* storage off */ }
          notifyDesktop(a.level === "critical" ? "Drive almost full" : "Drive filling up", a.message);
        }
      } catch { /* engine busy or offline: try again later */ }
    };
    check();
    const t = window.setInterval(check, 10 * 60 * 1000);
    return () => { live = false; window.clearInterval(t); };
  }, [api, actionsGen, generation]);

  return alerts;
}
