import { useCallback, useState, type ReactNode } from "react";
import type { ActionJob, Impact, MovePlan, RecyclePlan, Risk, Severity } from "../lib/types";
import { formatBytes, formatCount, middleEllipsis } from "../lib/format";
import { isTauri, pickFolder } from "../lib/platform";
import { useApp } from "../state";
import { IconFolder, IconMove } from "./Icons";

const RISK_TEXT: Record<Risk, string> = { safe: "Safe", review: "Check first", careful: "Careful" };
const RISK_CLASS: Record<Risk, string> = { safe: "good", review: "warn", careful: "bad" };

export function RiskBadge({ risk }: { risk: Risk }) {
  return <span className={`badge ${RISK_CLASS[risk]}`} title={riskHint(risk)}>{RISK_TEXT[risk]}</span>;
}

// ── What happens if you remove it ────────────────────────────────

const SEVERITY_TEXT: Record<Severity, string> = { none: "Nothing breaks", slow: "Needs a reinstall or rebuild", breaks: "Breaks something" };
const SEVERITY_CLASS: Record<Severity, string> = { none: "good", slow: "warn", breaks: "bad" };

export function ImpactBadge({ severity }: { severity: Severity }) {
  return <span className={`badge ${SEVERITY_CLASS[severity]}`}>{SEVERITY_TEXT[severity]}</span>;
}

/** "If you remove it: ..." under a suggestion, with the details one click away */
export function ImpactLine({ impact }: { impact?: Impact }) {
  const [open, setOpen] = useState(impact?.severity === "breaks");
  if (!impact) return null;
  const more = impact.details.some((d) => d !== impact.headline) || !!impact.recover;
  return (
    <div className={`impact ${impact.severity}`}>
      <div className="impact-head">
        <span className="impact-label">If you remove it:</span>
        <ImpactBadge severity={impact.severity} />
        <span className="impact-text">{impact.headline}</span>
        {more && <button className="btn ghost small" onClick={() => setOpen(!open)}>{open ? "Less" : "What exactly?"}</button>}
      </div>
      {open && more && <ImpactDetails impact={impact} />}
    </div>
  );
}

export function ImpactDetails({ impact }: { impact: Impact }) {
  return (
    <div className="impact-details">
      <ul>{impact.details.filter((d) => d !== impact.headline).map((d, i) => <li key={i}>{d}</li>)}</ul>
      {impact.recover && <div className="impact-recover"><b>To get it back:</b> <span className="selectable">{impact.recover}</span></div>}
    </div>
  );
}

/**
 * The review in a confirm dialog: counts by severity, and one checkbox per
 * item that breaks something. Nothing that breaks goes without its own tick.
 */
export function ImpactReview({ plan, acked, onAck }: {
  plan: RecyclePlan;
  acked: Set<string>;
  onAck: (path: string, on: boolean) => void;
}) {
  const ok = plan.items.filter((i) => i.ok);
  const breaks = ok.filter((i) => i.impact?.severity === "breaks");
  const slow = ok.filter((i) => i.impact?.severity === "slow");
  const none = ok.length - breaks.length - slow.length;
  return (
    <div className="impact-review">
      <div className="impact-counts">
        {breaks.length > 0 && <span><ImpactBadge severity="breaks" /> {formatCount(breaks.length)}</span>}
        {slow.length > 0 && <span><ImpactBadge severity="slow" /> {formatCount(slow.length)}</span>}
        {none > 0 && <span><ImpactBadge severity="none" /> {formatCount(none)}</span>}
      </div>
      {breaks.length > 0 && (
        <>
          <p className="impact-warn">
            {breaks.length === 1 ? "This item breaks something" : `These ${formatCount(breaks.length)} items break something`} if
            you remove {breaks.length === 1 ? "it" : "them"}. Tick each one to confirm you understand.
          </p>
          {breaks.map((it) => (
            <label key={it.path} className={"impact-ack" + (acked.has(it.path) ? " on" : "")}>
              <input type="checkbox" checked={acked.has(it.path)} onChange={(e) => onAck(it.path, e.target.checked)} />
              <div>
                <div className="ellipsis selectable" title={it.path}><b>{middleEllipsis(it.path, 70)}</b> · {formatBytes(it.size)}</div>
                <div className="impact-text">{it.impact!.headline}</div>
                <ImpactDetails impact={it.impact!} />
              </div>
            </label>
          ))}
        </>
      )}
    </div>
  );
}

/** Items of a plan that break something and still need a tick */
export function unackedCount(plan: RecyclePlan, acked: Set<string>): number {
  return plan.items.filter((i) => i.ok && i.impact?.severity === "breaks" && !acked.has(i.path)).length;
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
