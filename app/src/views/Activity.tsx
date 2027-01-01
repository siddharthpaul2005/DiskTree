import { useEffect, useState } from "react";
import { useApp } from "../state";
import type { ActionRecord, Impact } from "../lib/types";
import { formatAgo, formatBytes, formatCount, middleEllipsis } from "../lib/format";
import { Empty, LoadError, Loading, PageHead } from "../components/common";
import { ConfirmDialog, ImpactBadge, ImpactDetails, useActionRunner } from "../components/actions";
import { IconHistory, IconUndo } from "../components/Icons";

const STATE_TEXT: Record<ActionRecord["state"], string> = {
  done: "Done", partial: "Done, some items skipped", undone: "Undone", failed: "Failed",
};

export function ActivityView() {
  const { api, actionsGen, notify } = useApp();
  const [list, setList] = useState<ActionRecord[] | null>(null);
  const [error, setError] = useState<string | null>(null);
  const [attempt, setAttempt] = useState(0);
  const [undo, setUndo] = useState<ActionRecord | null>(null);
  const { run, ui } = useActionRunner();

  useEffect(() => {
    let live = true;
    setError(null);
    api.actions(200).then((a) => live && setList(a)).catch((e) => live && setError(e?.message ?? String(e)));
    return () => { live = false; };
  }, [api, actionsGen, attempt]);

  const doUndo = async (a: ActionRecord) => {
    setUndo(null);
    const job = await run(a.kind === "move" ? "Moving the folder back" : "Restoring from the Recycle Bin", () => api.undo(a.id));
    const r = job?.result;
    if (job && r && r.state === "done") {
      notify(r.errors?.length
        ? `Restored ${formatCount(r.restored)} items. ${r.errors.length} couldn't be restored.`
        : a.kind === "move" ? "The folder is back where it was." : "Everything is back where it was.");
    }
  };

  return (
    <>
      <PageHead
        title="Activity"
        sub="Everything you've cleaned up. Changed your mind? Put it back from here."
      />
      <div className="page">
        {error ? <LoadError message={error} onRetry={() => setAttempt((x) => x + 1)} /> : !list ? <Loading /> : list.length === 0 ? (
          <section className="glass card">
            <Empty icon={<IconHistory />} title="Nothing yet">
              <p>Cleanups you do in Clean up, Duplicates or Explore are listed here, with a way to undo them.</p>
            </Empty>
          </section>
        ) : (
          <section className="glass card">
            {list.map((a) => (
              <div key={a.id} className="activity">
                <div className="activity-main">
                  <div className="primary">{a.title}</div>
                  <div className="secondary">
                    {formatAgo(a.created_at)} · {formatBytes(a.bytes)} ·{" "}
                    <span className={a.state === "undone" ? "muted" : a.state === "partial" ? "warn-text" : ""}>{STATE_TEXT[a.state]}</span>
                  </div>
                  {a.kind === "move" && a.src && (
                    <div className="secondary selectable">{middleEllipsis(a.src, 60)} → {middleEllipsis(a.dest ?? "", 60)}</div>
                  )}
                  {a.items && a.items.length > 0 && (
                    <div className="secondary selectable" title={a.items.map((i) => i.path).join("\n")}>
                      {middleEllipsis(a.items[0].path, 80)}{a.items.length > 1 ? ` and ${a.items.length - 1} more` : ""}
                    </div>
                  )}
                  {a.state !== "undone" && <BrokeNote items={a.items} undoable={a.undoable} />}
                  {a.undo_errors && a.undo_errors.length > 0 && (
                    <div className="secondary warn-text">{a.undo_errors.length} items couldn't be restored: {a.undo_errors[0].error}</div>
                  )}
                </div>
                {a.undoable
                  ? <button className="btn small" onClick={() => setUndo(a)}><IconUndo /> Undo</button>
                  : a.kind === "empty-bin" ? <span className="muted small-note">Can't be undone</span> : null}
              </div>
            ))}
          </section>
        )}
      </div>

      {undo && (
        <ConfirmDialog
          title="Undo this cleanup?"
          confirmLabel="Undo"
          onConfirm={() => doUndo(undo)}
          onCancel={() => setUndo(null)}
        >
          <p className="muted">
            {undo.kind === "move"
              ? "DiskTree copies the folder back to its old place and removes the link. Close programs using it first."
              : "Everything this cleanup moved to the Recycle Bin goes back where it was. Items you've since emptied from the Recycle Bin can't come back."}
          </p>
        </ConfirmDialog>
      )}
      {ui}
    </>
  );
}

/** What a past cleanup broke, as DiskTree warned before it ran, and how to get it back. */
function BrokeNote({ items, undoable }: { items: ActionRecord["items"]; undoable: boolean }) {
  const [open, setOpen] = useState(false);
  const hits = (items ?? []).filter((i): i is typeof i & { impact: Impact } => !!i.impact && i.impact.severity !== "none" && !i.error);
  if (hits.length === 0) return null;
  const breaks = hits.filter((i) => i.impact.severity === "breaks");
  const worst = breaks[0] ?? hits[0];
  return (
    <div className={"impact activity-impact " + worst.impact.severity}>
      <div className="impact-head">
        <ImpactBadge severity={worst.impact.severity} />
        <span className="grow">
          {breaks.length > 0
            ? `This broke something: ${worst.impact.headline}`
            : `Needs a reinstall or rebuild: ${worst.impact.headline}`}
          {hits.length > 1 && ` (and ${hits.length - 1} more)`}
        </span>
        <button className="link" onClick={() => setOpen((o) => !o)}>{open ? "Hide" : "How to fix it"}</button>
      </div>
      {open && (
        <div className="impact-details">
          {undoable && <p>The quickest fix is <b>Undo</b>, which puts everything back as it was.</p>}
          {hits.map((i) => (
            <div key={i.path} className="activity-impact-item">
              <div className="secondary selectable">{middleEllipsis(i.path, 80)}</div>
              <ImpactDetails impact={i.impact} />
            </div>
          ))}
        </div>
      )}
    </div>
  );
}
