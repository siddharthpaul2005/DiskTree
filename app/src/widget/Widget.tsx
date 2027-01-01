import { useEffect, useRef, useState, type ReactNode, type RefObject } from "react";
import type { Api } from "../lib/api";
import type { DiskHealth, Drive, DriveAlert, DriveHistory } from "../lib/types";
import { formatBytes, formatPct } from "../lib/format";
import { Donut, Figure, fullTone, fullWords } from "../components/Charts";
import { connectEngine, showMainWindow, startWindowDrag, widgetRemove, type WidgetSpec } from "../lib/platform";
import { IconArrowRight, IconBroom, IconClose, IconDrive, IconFile, IconFolder, IconSpark, IconTrend, IconUsb } from "../components/Icons";
import logoUrl from "../assets/logo.svg";

/** Which widget this window is, from its address (set by the desktop shell). */
function spec(): WidgetSpec {
  const q = new URLSearchParams(window.location.search);
  const kind = (q.get("kind") ?? "drives") as WidgetSpec["kind"];
  return { id: q.get("id") ?? "drives", kind, path: q.get("path") ?? undefined };
}

function useEngine(): Api | null {
  const [api, setApi] = useState<Api | null>(null);
  useEffect(() => {
    let live = true;
    const connect = async () => {
      try { const a = await connectEngine(); if (live) setApi(a); }
      catch { if (live) window.setTimeout(connect, 2000); } // the engine is still starting
    };
    connect();
    return () => { live = false; };
  }, []);
  return api;
}

/** Loads `fn` now and every `ms`, keeping the last good answer. */
function usePoll<T>(api: Api | null, ms: number, fn: (api: Api) => Promise<T>) {
  const [data, setData] = useState<T | null>(null);
  const [error, setError] = useState<string | null>(null);
  useEffect(() => {
    if (!api) return;
    let live = true;
    const load = async () => {
      try { const d = await fn(api); if (live) { setData(d); setError(null); } }
      catch (e: any) { if (live) setError(e?.message ?? String(e)); }
    };
    load();
    const t = window.setInterval(load, ms);
    return () => { live = false; window.clearInterval(t); };
  }, [api]); // eslint-disable-line react-hooks/exhaustive-deps
  return { data, error };
}

/**
 * Sizes the widget window to its content: measures the content as it really
 * renders (fonts, number of drives, notes) instead of guessing, and follows
 * it when it changes.
 */
function useFitToContent(ref: RefObject<HTMLDivElement | null>) {
  useEffect(() => {
    const el = ref.current;
    if (!el) return;
    let last = 0;
    const fit = () => {
      const h = Math.min(Math.max(Math.ceil(el.getBoundingClientRect().height) + 2, 90), 560);
      if (Math.abs(h - last) < 1) return;
      last = h;
      import("@tauri-apps/api/window").then(({ getCurrentWindow, LogicalSize }) =>
        getCurrentWindow().setSize(new LogicalSize(300, h))).catch(() => {});
    };
    const ro = new ResizeObserver(fit);
    ro.observe(el);
    fit();
    return () => ro.disconnect();
  }, [ref]);
}

export function Widget() {
  const s = spec();
  const api = useEngine();
  if (s.kind === "health") return <HealthWidget id={s.id} api={api} />;
  if (s.kind === "folder" && s.path) return <FolderWidget id={s.id} api={api} path={s.path} />;
  if (s.kind === "drive" && s.path) return <DriveRingWidget id={s.id} api={api} root={s.path} />;
  if (s.kind === "cleanup") return <CleanupWidget id={s.id} api={api} />;
  if (s.kind === "largest") return <LargestWidget id={s.id} api={api} />;
  if (s.kind === "trend") return <TrendWidget id={s.id} api={api} />;
  if (s.kind === "ask") return <AskWidget id={s.id} />;
  return <DrivesWidget id={s.id} api={api} />;
}

function Shell({ id, title, icon, children }: { id: string; title: string; icon?: ReactNode; children: ReactNode }) {
  const inner = useRef<HTMLDivElement>(null);
  useFitToContent(inner);
  return (
    <div className="widget">
      <div className="widget-inner" ref={inner}>
      <header className="widget-head" onMouseDown={(e) => { if (e.button === 0 && !(e.target as HTMLElement).closest("button")) startWindowDrag(); }}>
        {icon ?? <img src={logoUrl} alt="" />}
        <span className="grow ellipsis" title={title}>{title}</span>
        <button className="widget-x" aria-label="Close the widget" title="Close" onClick={() => widgetRemove(id)}>
          <IconClose />
        </button>
      </header>
      {children}
      </div>
    </div>
  );
}

const Msg = ({ children }: { children: ReactNode }) => <div className="widget-msg">{children}</div>;

// ── Drive space ──

function DrivesWidget({ id, api }: { id: string; api: Api | null }) {
  const { data, error } = usePoll(api, 30_000, async (a) => {
    const [d, al] = await Promise.all([a.drives(), a.alerts().catch(() => [] as DriveAlert[])]);
    return { drives: d.filter((x) => x.ready && x.total > 0 && x.type !== "cdrom"), alerts: al };
  });
  const drives: Drive[] | null = data?.drives ?? null;
  const level = (root: string) => data?.alerts.find((a) => a.drive.toUpperCase() === root.toUpperCase())?.level;

  return (
    <Shell id={id} title="Drives">
      {error && !drives ? <Msg>The engine isn't answering. It'll try again shortly.</Msg>
        : !drives ? <Msg>Starting…</Msg>
        : drives.length === 0 ? <Msg>No drives to show.</Msg>
        : (
          <ul className="widget-drives">
            {drives.map((d, i) => {
              const frac = (d.total - d.free) / d.total;
              const lv = level(d.root) ?? (frac >= 0.95 ? "critical" : frac >= 0.75 ? "warning" : undefined);
              return (
                <li key={d.root} style={{ animationDelay: `${i * 50}ms` }}>
                  <button className={"widget-drive" + (lv ? " " + lv : "")} onClick={() => showMainWindow("home")}
                    title={`${d.label || d.root}: ${formatBytes(d.free)} free of ${formatBytes(d.total)}`}>
                    <span className="widget-drive-top">
                      {d.type === "removable" ? <IconUsb /> : <IconDrive />}
                      <span className="widget-root">{d.root.replace(/\\$/, "")}</span>
                      <span className="widget-label ellipsis">{d.label}</span>
                      <span className="grow" />
                      <span className="widget-free num">{formatBytes(d.free)} free</span>
                    </span>
                    <Meter frac={frac} label={`${d.root} is ${formatPct(frac)} full`} />
                    <span className="widget-sub num">{formatPct(frac)} full · {formatBytes(d.total)}</span>
                  </button>
                </li>
              );
            })}
          </ul>
        )}
    </Shell>
  );
}

function Meter({ frac, label }: { frac: number; label: string }) {
  return (
    <span className="widget-meter" role="meter" aria-valuemin={0} aria-valuemax={100} aria-valuenow={Math.round(frac * 100)} aria-label={label}>
      <span style={{ width: `${Math.max(1, Math.min(1, frac) * 100)}%` }} />
    </span>
  );
}

// ── Disk health ──

const VERDICT: Record<DiskHealth["verdict"], string> = { good: "Good", watch: "Keep an eye on it", replace: "Back up now", unknown: "Unknown" };

function HealthWidget({ id, api }: { id: string; api: Api | null }) {
  // Health changes slowly: every 5 minutes is plenty
  const { data: disks, error } = usePoll(api, 5 * 60_000, (a) => a.diskHealth());

  return (
    <Shell id={id} title="Disk health">
      {error && !disks ? <Msg>The engine isn't answering. It'll try again shortly.</Msg>
        : !disks ? <Msg>Reading the disks…</Msg>
        : disks.length === 0 ? <Msg>No disks reported their health.</Msg>
        : (
          <ul className="widget-drives">
            {disks.map((d, i) => {
              const life = d.nvme ? Math.max(0, 100 - d.nvme.life_used_pct) : null;
              return (
                <li key={d.number} style={{ animationDelay: `${i * 50}ms` }}>
                  <div className={"widget-drive health " + d.verdict} title={d.notes.join("\n")}>
                    <span className="widget-drive-top">
                      <IconDrive />
                      <span className="widget-root ellipsis" title={d.model}>{d.drives.map((x) => x.replace(/\\$/, "")).join(" ") || `Disk ${d.number}`}</span>
                      <span className="grow" />
                      <span className={"widget-verdict " + d.verdict}>{VERDICT[d.verdict]}</span>
                    </span>
                    <span className="widget-sub ellipsis">{[d.media, d.bus, formatBytes(d.size)].filter(Boolean).join(" · ")} · {d.model}</span>
                    {d.nvme && life != null && (
                      <>
                        <Meter frac={life / 100} label={`${life}% of rated life left`} />
                        <span className="widget-stats num">
                          <span><b>{life}%</b> life left</span>
                          <span><b>{d.nvme.temperature_c}°C</b></span>
                          <span><b>{formatBytes(d.nvme.bytes_written)}</b> written</span>
                        </span>
                      </>
                    )}
                    {d.verdict !== "good" && d.notes[0] && <span className="widget-note">{d.notes[0]}</span>}
                  </div>
                </li>
              );
            })}
          </ul>
        )}
    </Shell>
  );
}

// ── One folder ──

interface Baseline { size: number; at: number }

function FolderWidget({ id, api, path }: { id: string; api: Api | null; path: string }) {
  // Measuring a folder reads every file name in it, so every 10 minutes
  const { data, error } = usePoll(api, 10 * 60_000, (a) => a.folderSize(path));
  const name = path.replace(/[\\/]+$/, "").split(/[\\/]/).pop() || path;

  // Growth since the widget was added, kept in this window's storage
  const key = `disktree-widget-baseline-${id}`;
  const [base, setBase] = useState<Baseline | null>(() => {
    try { return JSON.parse(localStorage.getItem(key) ?? "null"); } catch { return null; }
  });
  useEffect(() => {
    if (data && !base) {
      const b = { size: data.size, at: Date.now() };
      localStorage.setItem(key, JSON.stringify(b));
      setBase(b);
    }
  }, [data, base, key]);
  const delta = data && base ? data.size - base.size : 0;

  return (
    <Shell id={id} title={name} icon={<IconFolder />}>
      {error && !data ? <Msg>{error.includes("No such folder") ? "This folder no longer exists." : "Couldn't measure the folder. Trying again later."}</Msg>
        : !data ? <Msg>Measuring…</Msg>
        : (
          <button className="widget-drive widget-folder" onClick={() => showMainWindow("home")} title={path}>
            <span className="widget-big num">{formatBytes(data.size)}</span>
            <span className="widget-sub ellipsis">{path}</span>
            <span className="widget-sub num">
              {data.files.toLocaleString()} files
              {base && Math.abs(delta) >= 1024 * 1024 && (
                <> · <span className={delta > 0 ? "up" : "down"}>{delta > 0 ? "+" : "−"}{formatBytes(Math.abs(delta))}</span> since {new Date(base.at).toLocaleDateString()}</>
              )}
            </span>
          </button>
        )}
    </Shell>
  );
}

// ── One drive as a ring ──

const RING = { "": "var(--blue)", warn: "#ff8f47", bad: "var(--red)" };

function DriveRingWidget({ id, api, root }: { id: string; api: Api | null; root: string }) {
  const { data, error } = usePoll(api, 30_000, (a) => a.drives());
  const d = data?.find((x) => x.root.toUpperCase() === root.toUpperCase());
  const name = root.replace(/\\$/, "");
  const frac = d && d.total ? d.used / d.total : 0;
  return (
    <Shell id={id} title={d?.label ? `${d.label} (${name})` : name} icon={<IconDrive />}>
      {!data ? <Msg>{error ? "The engine isn't answering. It'll try again shortly." : "Starting…"}</Msg>
        : !d?.ready ? <Msg>{name} isn't connected.</Msg>
        : (
          <button className="widget-ring" onClick={() => showMainWindow("home")} title="Open DiskTree">
            <Donut size={104} label={`${name} is ${formatPct(frac)} full`} slices={[
              { label: "Used", value: d.used, color: RING[fullTone(frac)] }, { label: "Free", value: d.free, color: "var(--free)" },
            ]}><span className="donut-value"><Figure text={formatPct(frac)} /></span></Donut>
            <span className="widget-ring-side">
              <span className="widget-big num">{formatBytes(d.free)}</span>
              <span className="widget-sub">free of {formatBytes(d.total)}</span>
              <span className={"pill " + (fullTone(frac) || "good")}>{fullWords(frac)}</span>
            </span>
          </button>
        )}
    </Shell>
  );
}

// ── From the last scan: what can go, and what's biggest ──

/**
 * Loads something that comes from the last scan. The engine is only asked
 * again after a new scan, or every few minutes in case things were cleaned.
 * `null` data means nothing has been scanned since DiskTree started.
 */
function useScanData<T>(api: Api | null, fn: (a: Api) => Promise<T>) {
  const last = useRef<{ at: number; loaded: number; value: T } | null>(null);
  return usePoll(api, 15_000, async (a) => {
    const at = (await a.status()).result?.finished_at;
    if (!at) return { value: null };
    if (last.current?.at !== at || Date.now() - last.current.loaded > 3 * 60_000) {
      last.current = { at, loaded: Date.now(), value: await fn(a) };
    }
    return { value: last.current.value };
  });
}

function NeedsScan({ error }: { error: boolean }) {
  return error ? <Msg>The engine isn't answering. It'll try again shortly.</Msg> : (
    <div className="widget-cta">
      <span>Scan a drive first, then this fills in.</span>
      <button className="btn small primary" onClick={() => showMainWindow("home")}>Choose a drive</button>
    </div>
  );
}

function CleanupWidget({ id, api }: { id: string; api: Api | null }) {
  const { data, error } = useScanData(api, (a) => a.advice());
  const v = data?.value;
  return (
    <Shell id={id} title="Space to free" icon={<IconBroom />}>
      {!data && !error ? <Msg>Starting…</Msg> : !v ? <NeedsScan error={!data} />
        : v.total === 0 ? <Msg>Nothing to clean up. All tidy.</Msg>
        : (
          <div className="widget-cta">
            <span>
              <span className="widget-big num">{formatBytes(v.total)}</span>
              <span className="widget-sub">{v.safe_total > 0 ? `${formatBytes(v.safe_total)} of it is safe to remove` : "Look before you remove"}</span>
            </span>
            <button className="btn small primary" onClick={() => showMainWindow("cleanup")}>Review</button>
          </div>
        )}
    </Shell>
  );
}

function LargestWidget({ id, api }: { id: string; api: Api | null }) {
  const { data, error } = useScanData(api, (a) => a.topFiles(5));
  const files = data?.value;
  return (
    <Shell id={id} title="Biggest files" icon={<IconFile />}>
      {!data && !error ? <Msg>Starting…</Msg> : !files ? <NeedsScan error={!data} />
        : files.length === 0 ? <Msg>No files in the last scan.</Msg>
        : (
          <ul className="widget-files">
            {files.map((f) => (
              <li key={f.path}>
                <button onClick={() => api?.reveal(f.path).catch(() => {})} title={`Show in File Explorer: ${f.path}`}>
                  <span className="ellipsis">{f.name}</span><b className="num">{formatBytes(f.size)}</b>
                </button>
              </li>
            ))}
          </ul>
        )}
    </Shell>
  );
}

// ── How fast the drives are filling ──

/** The forecast in words a person would use. */
export function fillWords(d: Pick<DriveHistory, "forecast">): string {
  const f = d.forecast;
  if (!f.enough_data) return "Still learning. Check back in a few days.";
  if (f.bytes_per_day <= 0 || f.days_left < 0) return "Not filling up";
  if (f.days_left > 730) return "Room for years at this rate";
  if (f.days_left > 60) return `Full in about ${Math.round(f.days_left / 30)} months`;
  const days = Math.max(1, Math.round(f.days_left));
  return `Full in about ${days} day${days === 1 ? "" : "s"}`;
}

function Spark({ d }: { d: DriveHistory }) {
  const p = d.points.slice(-120);
  if (p.length < 2) return null;
  const [t0, t1] = [p[0][0], p[p.length - 1][0]];
  const lo = Math.min(...p.map((x) => x[1])), hi = Math.max(...p.map((x) => x[1]));
  // A flat line stays flat: don't blow tiny wobbles up to full height
  const span = Math.max(hi - lo, d.total * 0.02);
  const at = ([t, v]: [number, number]) => `${(((t - t0) / Math.max(1, t1 - t0)) * 100).toFixed(1)},${(24 - ((v - lo) / span) * 20).toFixed(1)}`;
  return <svg className="widget-spark" viewBox="0 0 100 28" preserveAspectRatio="none" aria-hidden><polyline points={p.map(at).join(" ")} /></svg>;
}

function TrendWidget({ id, api }: { id: string; api: Api | null }) {
  const { data, error } = usePoll(api, 5 * 60_000, (a) => a.history(""));
  return (
    <Shell id={id} title="Filling up" icon={<IconTrend />}>
      {!data ? <Msg>{error ? "The engine isn't answering. It'll try again shortly." : "Starting…"}</Msg>
        : data.drives.length === 0 ? <Msg>No history yet. Check back tomorrow.</Msg>
        : (
          <ul className="widget-drives">
            {data.drives.map((d) => {
              const soon = d.forecast.enough_data && d.forecast.bytes_per_day > 0 && d.forecast.days_left >= 0 && d.forecast.days_left <= 60;
              return (
                <li key={d.root}>
                  <button className="widget-drive" onClick={() => showMainWindow("trends")}>
                    <span className="widget-drive-top">
                      <span className="widget-root">{d.root.replace(/\\$/, "")}</span><span className="grow" />
                      <span className="widget-free num">{formatBytes(d.free)} free</span>
                    </span>
                    <Spark d={d} />
                    <span className={"widget-sub" + (soon ? " soon" : "")}>{fillWords(d)}</span>
                  </button>
                </li>
              );
            })}
          </ul>
        )}
    </Shell>
  );
}

// ── Ask from the desktop ──

function AskWidget({ id }: { id: string }) {
  const [q, setQ] = useState("");
  return (
    <Shell id={id} title="Ask DiskTree" icon={<IconSpark />}>
      <form className="widget-ask" onSubmit={(e) => {
        e.preventDefault();
        if (!q.trim()) return;
        showMainWindow(undefined, q.trim());
        setQ("");
      }}>
        <input value={q} onChange={(e) => setQ(e.target.value)} placeholder="Why is my drive so full?" aria-label="Ask DiskTree a question" />
        <button type="submit" disabled={!q.trim()} aria-label="Ask"><IconArrowRight /></button>
      </form>
    </Shell>
  );
}
