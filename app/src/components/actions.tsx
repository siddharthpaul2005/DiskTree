import { useCallback, useState, type ReactNode } from "react";
import type { ActionJob, MovePlan, Risk } from "../lib/types";
import { formatBytes, formatCount, middleEllipsis } from "../lib/format";
import { isTauri, pickFolder } from "../lib/platform";
import { useApp } from "../state";
import { IconFolder, IconMove } from "./Icons";

const RISK_TEXT: Record<Risk, string> = { safe: "Safe", review: "Check first", careful: "Careful" };
const RISK_CLASS: Record<Risk, string> = { safe: "good", review: "warn", careful: "bad" };

export function RiskBadge({ risk }: { risk: Risk }) {
  return <span className={`badge ${RISK_CLASS[risk]}`} title={riskHint(risk)}>{RISK_TEXT[risk]}</span>;
}

export function riskHint(risk: Risk): string {
  if (risk === "safe") return "Recreated automatically or easy to get again";
  if (risk === "review") return "Probably not needed, but look before removing";
  return "Could be something you need. Only remove it if you are sure";
}

export function ConfirmDialog({ title, children, confirmLabel, danger, busy, confirmDisabled, onConfirm, onCancel }: {
  title: string;
  children: ReactNode;
  confirmLabel: string;
  danger?: boolean;
  busy?: boolean;
  confirmDisabled?: boolean;
  onConfirm: () => void;
  onCancel: () => void;
}) {
  return (
    <div className="overlay" role="dialog" aria-modal="true" aria-label={title}
      onKeyDown={(e) => { if (e.key === "Escape" && !busy) onCancel(); }}>
      <div className="glass dialog wide">
        <h2>{title}</h2>
        <div className="dialog-body">{children}</div>
        <div className="dialog-foot">
          <button className="btn" onClick={onCancel} disabled={busy}>Cancel</button>
          <button className={"btn " + (danger ? "danger" : "primary")} onClick={onConfirm} disabled={busy || confirmDisabled} autoFocus>
            {confirmLabel}
          </button>
        </div>
      </div>
    </div>
  );
}

function ProgressDialog({ title, job }: { title: string; job: ActionJob | null }) {
  const pct = job && job.bytes_total ? Math.min(1, job.bytes_done / job.bytes_total) : 0;
  return (
    <div className="overlay" role="dialog" aria-modal="true" aria-label={title}>
      <div className="glass dialog">
        <h2>{title}</h2>
        <div className="progress" style={{ marginTop: 18 }}>
          <span style={{ width: `${(job?.bytes_total ? pct : 0.15) * 100}%` }}
            className={job?.bytes_total ? "" : "indeterminate"} />
        </div>
        <p className="muted" style={{ marginTop: 10 }}>
          {job?.bytes_total ? `${formatBytes(job.bytes_done)} of ${formatBytes(job.bytes_total)}` : "Working…"}
        </p>
      </div>
    </div>
  );
}

/**
 * Runs an engine action (which starts a background job), shows progress
 * until it finishes and returns the finished job. Errors become toasts.
 */
export function useActionRunner() {
  const { api, notify, actionsChanged } = useApp();
  const [running, setRunning] = useState<{ title: string; job: ActionJob | null } | null>(null);

  const run = useCallback(async (title: string, start: () => Promise<unknown>): Promise<ActionJob | null> => {
    setRunning({ title, job: null });
    try {
      await start();
      const job = await api.waitForJob((j) => setRunning({ title, job: j }));
      actionsChanged();
      if (job.state === "failed" || job.result?.state === "failed") {
        notify(job.result?.error || "The action failed. Nothing was changed.", true);
        return job;
      }
      return job;
    } catch (e: any) {
      notify(e?.message ?? String(e), true);
      return null;
    } finally {
      setRunning(null);
    }
  }, [api, notify, actionsChanged]);

  const ui = running ? <ProgressDialog title={running.title} job={running.job} /> : null;
  return { run, ui, busy: !!running };
}

/** "Move to another drive": pick a destination, see the plan, then move. */
export function MoveDialog({ src, size, onClose }: { src: string; size: number; onClose: () => void }) {
  const { api, notify } = useApp();
  const { run, ui } = useActionRunner();
  const [dest, setDest] = useState("");
  const [plan, setPlan] = useState<MovePlan | null>(null);
  const [checking, setChecking] = useState(false);

  const check = async (d: string) => {
    setDest(d);
    setPlan(null);
    if (!d.trim()) return;
    setChecking(true);
    try { setPlan(await api.moveFolder(src, d.trim(), true)); }
    catch (e: any) { notify(e.message, true); }
    setChecking(false);
  };
  const browse = async () => {
    const d = await pickFolder("Choose where to move it");
    if (d) check(d);
  };
  const go = async () => {
    if (!plan?.ok) return;
    const job = await run(`Moving ${baseNameOf(src)}`, () => api.moveFolder(src, dest.trim(), false));
    if (job && job.state === "done" && job.result?.state === "done") {
      notify(`Moved to ${job.result.dest}. ${formatBytes(job.result.bytes)} freed. Undo it in Activity.`);
      onClose();
    }
  };

  return (
    <>
      <ConfirmDialog
        title="Move to another drive"
        confirmLabel="Move folder"
        confirmDisabled={checking || !plan?.ok}
        onConfirm={go}
        onCancel={onClose}
      >
        <p className="muted">
          DiskTree copies <b className="selectable">{middleEllipsis(src, 60)}</b> ({formatBytes(size)}) to the drive you
          pick, checks the copy, then leaves a link in its place. Programs keep finding it at the old path. You can undo
          it in Activity.
        </p>
        <div className="folder-form" style={{ marginTop: 16 }}>
          <input className="input" placeholder="Destination folder, e.g. D:\Moved" value={dest}
            onChange={(e) => { setDest(e.target.value); setPlan(null); }}
            onBlur={(e) => check(e.target.value)} onKeyDown={(e) => { if (e.key === "Enter") check(dest); }}
            aria-label="Destination folder" />
          {isTauri && <button className="btn" onClick={browse}><IconFolder /> Browse…</button>}
        </div>
        {plan && (
          <div className="plan">
            <div className="plan-line"><span>New location</span><b className="selectable">{plan.dest}</b></div>
            <div className="plan-line"><span>To copy</span><b>{formatBytes(plan.bytes)} in {formatCount(plan.files)} files</b></div>
            <div className="plan-line"><span>Free there</span><b>{formatBytes(plan.dest_free)}</b></div>
            {plan.problems.length > 0 ? (
              <ul className="plan-problems">{plan.problems.map((p) => <li key={p}>{p}</li>)}</ul>
            ) : (
              <div className="plan-ok"><IconMove /> Ready to move. Close any program using this folder first.</div>
            )}
          </div>
        )}
      </ConfirmDialog>
      {ui}
    </>
  );
}

function baseNameOf(p: string) {
  const parts = p.split(/[\\/]/).filter(Boolean);
  return parts[parts.length - 1] ?? p;
}
