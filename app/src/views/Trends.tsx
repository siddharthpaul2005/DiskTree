import { useEffect, useState } from "react";
import { useApp } from "../state";
import type { DiffResponse, DriveHistory, HistoryResponse, Settings } from "../lib/types";
import { formatBytes, formatDate, formatDelta, middleEllipsis } from "../lib/format";
import { Empty, LoadError, Loading, PageHead, RevealButton } from "../components/common";
import { IconTrend } from "../components/Icons";
import { GrowthSummary } from "../components/AiAssist";

const DAY = 86400;

export function TrendsView() {
  const { api, result, generation, actionsGen, notify, go, reveal } = useApp();
  const [hist, setHist] = useState<HistoryResponse | null>(null);
  const [grew, setGrew] = useState<DiffResponse | null>(null);
  const [settings, setSettings] = useState<Settings | null>(null);
  const [error, setError] = useState<string | null>(null);
  const [attempt, setAttempt] = useState(0);

  useEffect(() => {
    let live = true;
    setError(null);
    setGrew(null);
    api.history(result?.scan_path ?? "").then(async (h) => {
      if (!live) return;
      setHist(h);
      if (h.baseline != null && result) {
        try { const d = await api.diff(h.baseline, 12); if (live) setGrew(d); } catch { /* no diff */ }
      }
    }).catch((e) => live && setError(e?.message ?? String(e)));
    api.settings().then((s) => live && setSettings(s)).catch(() => {});
    return () => { live = false; };
  }, [api, result, generation, actionsGen, attempt]);

  const toggle = async (k: keyof Settings) => {
    if (!settings) return;
    try { setSettings(await api.saveSettings({ [k]: !settings[k] })); }
    catch (e: any) { notify(e.message, true); }
  };

  return (
    <>
      <PageHead
        title="Trends"
        sub="See how quickly your drives are filling up."
      />
      <div className="page">
        {error ? <LoadError message={error} onRetry={() => setAttempt((a) => a + 1)} /> : !hist ? <Loading /> : (
          <>
            {hist.drives.map((d) => <DriveTrend key={d.root} d={d} />)}

            <section className="glass card">
              <div className="card-head">
                <div>
                  <h2 className="card-title">What grew lately</h2>
                  <div className="card-sub">
                    {grew ? <>Compared with the snapshot from {formatDate(grew.snapshot.created_at)}.</>
                      : "Needs a snapshot of this scan from at least a day ago."}
                  </div>
                </div>
                {grew && <span className={"group-size" + (grew.net_delta > 0 ? " up" : "")}>{formatDelta(grew.net_delta)}</span>}
              </div>
              {!result ? (
                <p className="muted">Scan a drive or folder first.</p>
              ) : !grew ? (
                <p className="muted">
                  DiskTree saves an automatic snapshot each day you scan. Scan again tomorrow and this shows which folders
                  grew. You can also save one yourself in <button className="link" onClick={() => go("snapshots")}>Snapshots</button>.
                </p>
              ) : grew.dirs.filter((x) => x.delta !== 0).length === 0 ? (
                <p className="muted">Nothing changed in size.</p>
              ) : (
                grew.dirs.filter((x) => x.delta !== 0).slice(0, 12).map((x) => (
                  <div className="mini-row" key={x.path}>
                    <span className={"swatch"} style={{ background: x.delta > 0 ? "var(--orange)" : "var(--teal)" }} />
                    <span className="row-name">
                      <span className="primary" title={x.path}>{middleEllipsis(x.path, 80)}</span>
                      <span className="secondary">{formatBytes(Math.max(0, x.before))} → {formatBytes(Math.max(0, x.after))}</span>
                    </span>
                    <span className="row-size">{formatDelta(x.delta)}</span>
                    <span className="row-actions"><RevealButton onReveal={() => reveal(x.path)} /></span>
                  </div>
                ))
              )}
              {grew && grew.dirs.some((x) => x.delta !== 0) && <div style={{ marginTop: 12 }}><GrowthSummary diff={{ compared_with: grew.snapshot.created_at, net_delta: grew.net_delta, folders: grew.dirs.filter((x) => x.delta !== 0).slice(0, 15) }} /></div>}
            </section>

            {settings && (
              <section className="glass card">
                <h2 className="card-title">Tracking</h2>
                <div className="toggles">
                  <label className="check">
                    <input type="checkbox" checked={settings.alerts} onChange={() => toggle("alerts")} />
                    <span><b>Low-space alerts.</b> Notify me when a drive is nearly full or will be full within two weeks.</span>
                  </label>
                  <label className="check">
                    <input type="checkbox" checked={settings.auto_snapshot} onChange={() => toggle("auto_snapshot")} />
                    <span><b>Automatic snapshots.</b> Keep one snapshot a day of what I scan (the 10 newest per folder), for "What grew lately".</span>
                  </label>
                </div>
              </section>
            )}
          </>
        )}
      </div>
    </>
  );
}

function DriveTrend({ d }: { d: DriveHistory }) {
  const f = d.forecast;
  const used = d.total - d.free;
  let verdict: string;
  if (!f.enough_data) verdict = "Not enough history yet. Keep DiskTree open for a few days and the trend appears here.";
  else if (f.days_left < 0) verdict = f.bytes_per_day < 0
    ? `Shrinking by about ${formatBytes(-f.bytes_per_day)} a day.`
    : "Holding steady: not filling up.";
  else verdict = `Growing by about ${formatBytes(f.bytes_per_day)} a day. At this rate it's full in about ${
    Math.max(1, Math.round(f.days_left))} days (around ${formatDate(f.full_at)}).`;

  return (
    <section className="glass card" aria-label={`Drive ${d.root}`}>
      <div className="card-head">
        <div>
          <h2 className="card-title">{d.root.replace(/\\$/, "")} {d.label && <span className="muted">· {d.label}</span>}</h2>
          <div className="card-sub">{formatBytes(used)} used of {formatBytes(d.total)} · {verdict}</div>
        </div>
        <div className="space-free">
          <div className="big">{formatBytes(d.free)}</div>
          <div className="lbl">left</div>
        </div>
      </div>
      {d.alert.level !== "none" && (
        <div className={"banner" + (d.alert.level === "critical" ? " error" : "")} style={{ marginBottom: 12 }}>
          <span className="grow">{d.alert.message}</span>
        </div>
      )}
      {d.points.length < 2 ? (
        <Empty icon={<IconTrend />} title="One reading so far">
          <p>The chart starts once DiskTree has a second reading, about an hour from now.</p>
        </Empty>
      ) : <TrendChart d={d} />}
    </section>
  );
}

function TrendChart({ d }: { d: DriveHistory }) {
  const W = 760, H = 170, L = 52, R = 10, T = 10, B = 24;
  const pts = d.points;
  const t0 = pts[0][0];
  const tNow = pts[pts.length - 1][0];
  const f = d.forecast;
  // Show the forecast up to the full date, but no further than the history span ahead (min 2 weeks)
  const ahead = Math.max(14 * DAY, tNow - t0);
  const tEnd = f.enough_data && f.days_left >= 0 ? Math.min(f.full_at, tNow + ahead) : tNow;
  const x = (t: number) => L + ((t - t0) / Math.max(1, tEnd - t0)) * (W - L - R);
  const y = (v: number) => T + (1 - v / d.total) * (H - T - B);
  const line = pts.map(([t, v], i) => `${i ? "L" : "M"}${x(t).toFixed(1)},${y(v).toFixed(1)}`).join(" ");
  const area = `${line} L${x(tNow).toFixed(1)},${y(0)} L${x(t0).toFixed(1)},${y(0)} Z`;
  const last = pts[pts.length - 1];
  const fEndV = f.enough_data && f.days_left >= 0 ? Math.min(d.total, last[1] + f.bytes_per_day * (tEnd - tNow) / DAY) : 0;

  return (
    <svg className="trend" viewBox={`0 0 ${W} ${H}`} role="img"
      aria-label={`Used space on ${d.root} from ${formatDate(t0)} to now`}>
      {[0, 0.5, 1].map((g) => (
        <g key={g}>
          <line x1={L} x2={W - R} y1={y(d.total * g)} y2={y(d.total * g)} className="grid" />
          <text x={L - 8} y={y(d.total * g) + 4} textAnchor="end">{formatBytes(d.total * g)}</text>
        </g>
      ))}
      <path d={area} className="area" />
      <path d={line} className="used" />
      {tEnd > tNow && (
        <line x1={x(tNow)} y1={y(last[1])} x2={x(tEnd)} y2={y(fEndV)} className="forecast" />
      )}
      <text x={L} y={H - 6}>{formatDate(t0)}</text>
      <text x={x(tNow)} y={H - 6} textAnchor={tEnd > tNow ? "middle" : "end"}>Now</text>
      {tEnd > tNow && <text x={W - R} y={H - 6} textAnchor="end">{formatDate(tEnd)}</text>}
    </svg>
  );
}
