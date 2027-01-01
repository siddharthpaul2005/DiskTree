import { useCallback, useEffect, useState, type ReactNode } from "react";
import { useApp } from "../state";
import { WHOLE_PC, type Drive, type Place } from "../lib/types";
import { driveTitle, formatAgo, formatBytes, formatCount, formatDuration, formatPct } from "../lib/format";
import { canElevate, isTauri, pickFolder } from "../lib/platform";
import { Empty, Loading, PageHead } from "../components/common";
import { IconArrowRight, IconDrive, IconFolder, IconPlug, IconRefresh, IconShield, IconSpark, IconStack, IconUsb } from "../components/Icons";
import { Figure, fullTone, fullWords } from "../components/Charts";
import { setPendingQuestion } from "../lib/pendingQuestion";

export function HomeView() {
  const { api, startScan, result, go, notify, status, elevated, restartAsAdmin } = useApp();
  const [drives, setDrives] = useState<Drive[] | null>(null);
  const [folder, setFolder] = useState("");
  const [skipDev, setSkipDev] = useState(false);
  const [places, setPlaces] = useState<Place[]>([]);
  const [question, setQuestion] = useState("");

  useEffect(() => { api.places().then(setPlaces).catch(() => setPlaces([])); }, [api]);

  const loadDrives = useCallback(() => {
    setDrives(null);
    api.drives().then(setDrives).catch((e) => { notify(e.message, true); setDrives([]); });
  }, [api, notify]);

  useEffect(loadDrives, [loadDrives]);

  const scan = async (path: string) => {
    if (!path.trim()) return;
    try { await startScan(path.trim(), skipDev); }
    catch (e: any) { notify(e.message, true); }
  };

  const ready = drives?.filter((d) => d.ready) ?? [];
  const lastFailed = status?.state === "error" ? status.error : status?.state === "cancelled" ? "The last scan was cancelled." : "";

  return (
    <>
      <PageHead
        title="Your storage"
        sub="Choose a drive to see what's using the space. Scanning never changes your files."
        actions={<button className="btn" onClick={loadDrives}><IconRefresh /> Refresh drives</button>}
      />
      <div className="page">
        {lastFailed && <div className="banner error"><span className="grow">{lastFailed}</span></div>}

        <section>
          <h2 className="sr-only">Drives</h2>
          {drives === null ? (
            <Loading text="Reading drives…" />
          ) : ready.length === 0 ? (
            <div className="glass"><Empty title="No drives found">Try a folder path below.</Empty></div>
          ) : (
            <div className="drives">
              {ready.map((d) => <DriveCard key={d.root} drive={d} onScan={() => scan(d.root)} />)}
              <WholePcCard primary={!result} drives={ready} onScan={() => scan(WHOLE_PC)} />
            </div>
          )}
          {canElevate && !elevated && (
            <div className="admin-hint">
              <span>
                Windows keeps some folders private. To see everything, restart DiskTree as administrator.
              </span>
              <button className="btn small" onClick={() => restartAsAdmin()}><IconShield /> Restart as administrator</button>
            </div>
          )}
        </section>

        {result && (
          <div className="glass last-scan">
            <div className="grow">
            <div className="last-scan-path ellipsis selectable">Last scan: {result.scan_path}</div>
            <div className="last-scan-facts">
              <b><Figure text={formatBytes(result.total_size)} /></b> in {formatCount(result.total_files)} files, {formatAgo(result.finished_at)}, took {formatDuration(result.elapsed)}
            </div>
            </div>
            <button className="btn" onClick={() => scan(result.scan_path)}><IconRefresh /> Rescan</button>
            <button className="btn primary" onClick={() => go("overview")}>Open results <IconArrowRight /></button>
          </div>
        )}


        <section className="glass card">
          <div className="card-head">
            <div>
              <h2 className="card-title">Scan a folder</h2>
              <div className="card-sub">Quicker, if you already know where to look.</div>
            </div>
          </div>
          <form className="folder-form" onSubmit={(e) => { e.preventDefault(); scan(folder); }}>
            <input
              className="input mono"
              placeholder="C:\Users\you\Downloads"
              value={folder}
              onChange={(e) => setFolder(e.target.value)}
              spellCheck={false}
              aria-label="Folder path"
            />
            {isTauri && (
              <button type="button" className="btn" onClick={async () => { const p = await pickFolder(); if (p) setFolder(p); }}>
                <IconFolder /> Browse…
              </button>
            )}
            <button type="submit" className="btn primary" disabled={!folder.trim()}>Scan folder</button>
          </form>
          {places.length > 0 && (
            <div className="places" aria-label="Common folders">
              <span className="hint">Quick pick:</span>
              {places.map((p) => (
                <button
                  key={p.id}
                  type="button"
                  className={"place" + (folder === p.path ? " active" : "")}
                  title={p.path}
                  onClick={() => setFolder(p.path)}
                >
                  <IconFolder /> {p.name}
                </button>
              ))}
            </div>
          )}
          <label className="check" style={{ marginTop: 14 }}>
            <input type="checkbox" checked={skipDev} onChange={(e) => setSkipDev(e.target.checked)} />
            Skip developer folders (node_modules and .git)
          </label>
        </section>

        <form className="ask-bar" onSubmit={(e) => {
          e.preventDefault();
          if (!question.trim()) return;
          setPendingQuestion(question);
          go("ask");
        }}>
          <IconSpark className="ask-bar-icon" />
          <input className="ask-bar-input" value={question} onChange={(e) => setQuestion(e.target.value)}
            placeholder={result ? "Ask DiskTree: why is my drive so full? What can I clean safely?" : "Ask DiskTree anything about your storage"}
            aria-label="Ask DiskTree a question" />
          <button className="ask-send" type="submit" disabled={!question.trim()}>Ask</button>
          <button className="ask-bar-alt" type="button" onClick={() => go("connect")} title="Use Claude or another AI app you already have">
            <IconPlug /> Use Claude
          </button>
        </form>
      </div>
    </>
  );
}

/** "Scan the whole PC": every fixed drive in one scan, shown under "This PC". */
function WholePcCard({ drives, onScan, primary }: { drives: Drive[]; onScan: () => void; primary: boolean }) {
  const fixed = drives.filter((d) => d.type === "fixed");
  const total = fixed.reduce((s, d) => s + d.total, 0);
  const used = fixed.reduce((s, d) => s + d.used, 0);
  return (
    <DriveTile name="Whole PC" icon={<IconStack />} used={used} free={total - used} total={total}
      meta={`${fixed.map((d) => d.root.replace(/\\$/, "")).join(" and ")} together`}
      primary={primary} action="Scan whole PC" onScan={onScan} disabled={fixed.length === 0} />
  );
}

function DriveCard({ drive, onScan }: { drive: Drive; onScan: () => void }) {
  return (
    <DriveTile name={driveTitle(drive.label, drive.root, drive.type)} icon={drive.type === "removable" ? <IconUsb /> : <IconDrive />}
      used={drive.used} free={drive.free} total={drive.total}
      meta={drive.type === "removable" ? "USB drive" : drive.type === "network" ? "Network drive" : drive.type === "cdrom" ? "Disc" : "On this PC"}
      action={`Scan ${drive.root.replace(/\\$/, "")}`} onScan={onScan} />
  );
}

/** One drive: what's left, how full it is in words and as a bar, and one button. */
function DriveTile({ name, meta, icon, used, free, total, action, onScan, disabled, primary }: {
  name: string; meta: string; icon: ReactNode; used: number; free: number; total: number;
  action: string; onScan: () => void; disabled?: boolean; primary?: boolean;
}) {
  const frac = total ? used / total : 0;
  const tone = fullTone(frac);
  return (
    <div className="glass drive">
      <div className="drive-top">
        <div className="drive-icon">{icon}</div>
        <div style={{ minWidth: 0, flex: 1 }}>
          <div className="drive-name ellipsis" title={name}>{name}</div>
          <div className="drive-meta ellipsis">{meta}</div>
        </div>
      </div>
      <div>
        <div className="drive-line">
          <div className="drive-free"><Figure text={formatBytes(free)} /> <span>free</span></div>
          <span className={"pill " + (tone || "good")}>{fullWords(frac)}</span>
        </div>
        <div className={"meter " + tone} role="img" aria-label={`${name} is ${formatPct(frac)} full`}><span style={{ width: `${Math.max(1, frac * 100)}%` }} /></div>
        <div className="drive-nums"><span>{formatPct(frac)} full</span><span>{formatBytes(total)} in total</span></div>
      </div>
      <button className={"btn" + (primary ? " primary" : "")} onClick={onScan} disabled={disabled}>{action}</button>
    </div>
  );
}
