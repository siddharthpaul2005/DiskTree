import { useCallback, useEffect, useMemo, useState } from "react";
import { useApp } from "../state";
import type { Advice, AdviceGroup, RecyclePlan, Suggestion } from "../lib/types";
import { formatAgo, formatBytes, formatCount, middleEllipsis } from "../lib/format";
import { Empty, LoadError, Loading, PageHead, RevealButton, Stat } from "../components/common";
import { ConfirmDialog, ImpactLine, ImpactReview, RiskBadge, unackedCount, useActionRunner } from "../components/actions";
import { IconBroom, IconCopy, IconRefresh, IconShield, IconTrash } from "../components/Icons";
import { canElevate } from "../lib/platform";

type SettingsPage = "temp-files" | "apps" | "restore" | "virtual-memory" | "storage";

// Which Windows page frees an "elsewhere" item
function settingsPageFor(s: Suggestion): SettingsPage | null {
  if (s.fix === "uninstall") return "apps";
  if (s.fix !== "settings") return null;
  if (s.rule === "restore-points") return "restore";
  if (s.rule === "page-file") return "virtual-memory";
  return "temp-files";
}

// Pre-selected: safe to remove and nothing breaks
function preselect(s: Suggestion): boolean {
  return s.risk === "safe" && s.fix === "recycle" && s.impact?.severity !== "breaks";
}

export function CleanupView() {
  const { api, result, generation, actionsGen, go, reveal, notify, startScan, elevated, restartAsAdmin } = useApp();
  const [advice, setAdvice] = useState<Advice | null>(null);
  const [error, setError] = useState<string | null>(null);
  const [attempt, setAttempt] = useState(0);
  const [selected, setSelected] = useState<Set<string>>(new Set());
  const [plan, setPlan] = useState<RecyclePlan | null>(null);
  const [acked, setAcked] = useState<Set<string>>(new Set());
  const [emptyBin, setEmptyBin] = useState<Suggestion | null>(null);
  const { run, ui } = useActionRunner();

  useEffect(() => {
    let live = true;
    setError(null);
    api.advice().then((a) => {
      if (!live) return;
      setAdvice(a);
      // Safe items that break nothing start selected; everything else waits for you
      setSelected(new Set(a.items.filter(preselect).map((i) => i.id)));
    }).catch((e) => live && setError(e?.message ?? String(e)));
    return () => { live = false; };
  }, [api, generation, actionsGen, attempt]);

  const byGroup = useMemo(() => {
    const m = new Map<string, Suggestion[]>();
    for (const it of advice?.items ?? []) m.set(it.group, [...(m.get(it.group) ?? []), it]);
    return m;
  }, [advice]);

  const chosen = useMemo(
    () => (advice?.items ?? []).filter((i) => selected.has(i.id) && i.fix === "recycle"),
    [advice, selected]);
  const chosenBytes = chosen.reduce((s, i) => s + i.size, 0);

  const toggle = useCallback((id: string, on: boolean) => {
    setSelected((prev) => {
      const next = new Set(prev);
      if (on) next.add(id); else next.delete(id);
      return next;
    });
  }, []);

  const preview = async () => {
    try {
      setAcked(new Set());
      setPlan(await api.recycle(chosen.map((i) => ({ path: i.path, keep_folder: i.keep_folder })), true));
    } catch (e: any) { notify(e.message, true); }
  };

  const confirm = async () => {
    const items = chosen.map((i) => ({ path: i.path, keep_folder: i.keep_folder, acknowledged: acked.has(i.path) }));
    setPlan(null);
    const job = await run("Moving to the Recycle Bin", () => api.recycle(items, false));
    const r = job?.result;
    if (job && r && r.state !== "failed") {
      notify(`Freed ${formatBytes(r.bytes)}` +
        (r.skipped ? `. ${formatCount(r.skipped)} items in use were left alone` : "") +
        ". You can undo this in Activity.");
    }
  };

  const doEmptyBin = async (s: Suggestion) => {
    setEmptyBin(null);
    const drive = s.path.slice(0, 3);
    const job = await run("Emptying the Recycle Bin", () => api.emptyBin(drive, false));
    if (job?.result?.state === "done") notify(`Emptied the Recycle Bin on ${drive.slice(0, 2)}.`);
  };

  if (!result) return null;

  return (
    <>
      <PageHead
        title="Clean up"
        sub="Pick what to remove. It goes to the Recycle Bin, so you can undo it."
        actions={<button className="btn" onClick={() => startScan(result.scan_path, false).catch((e) => notify(e.message, true))}>
          <IconRefresh /> Rescan
        </button>}
      />
      <div className="page">
        {error ? <LoadError message={error} onRetry={() => setAttempt((a) => a + 1)} /> : !advice ? <Loading text="Looking for space to free…" /> : (
          <>
            <div className="stats">
              <Stat label="You can free" value={formatBytes(advice.total)} accent note="Everything suggested below" />
              <Stat label="Safe to remove" value={formatBytes(advice.safe_total)} note="Recreated automatically or easy to get again" />
              <Stat label="Selected" value={formatBytes(chosenBytes)} note={`${formatCount(chosen.length)} items`} />
            </div>

            {advice.stale && (
              <div className="banner">
                <IconRefresh style={{ width: 18, height: 18, color: "var(--accent)" }} />
                <span className="grow">Some sizes in other views are from before your cleanup. Rescan to update them.</span>
                <button className="btn small" onClick={() => startScan(result.scan_path, false).catch((e) => notify(e.message, true))}>Rescan</button>
              </div>
            )}

            {advice.items.length === 0 && (
              <section className="glass card">
                <Empty icon={<IconBroom />} title="Nothing to clean up">
                  <p>This scan has no caches, build output or leftovers worth removing.</p>
                </Empty>
              </section>
            )}

            {advice.groups.map((g) => {
              if (g.id === "duplicates") return <DuplicatesCard key={g.id} group={g} onOpen={() => go("duplicates")} />;
              const items = byGroup.get(g.id);
              if (!items?.length) return null;
              return (
                <GroupCard
                  key={g.id}
                  group={g}
                  items={items}
                  selected={selected}
                  onToggle={toggle}
                  onReveal={reveal}
                  onEmptyBin={setEmptyBin}
                  onSettings={(page) => api.openSettings(page).catch((e) => notify(e.message, true))}
                />
              );
            })}

            {canElevate && !elevated && advice.items.length > 0 && (
              <div className="admin-hint">
                <span>Some Windows caches are only readable by administrators, so they may be missing from this list.</span>
                <button className="btn small" onClick={() => restartAsAdmin(result.scan_path)}><IconShield /> Restart as administrator</button>
              </div>
            )}
          </>
        )}
      </div>

      {advice && advice.items.length > 0 && (
        <div className="action-bar glass" role="region" aria-label="Selected items">
          <span className="grow">
            <b>{formatCount(chosen.length)}</b> selected · <b>{formatBytes(chosenBytes)}</b>
          </span>
          <button className="btn" disabled={!chosen.length} onClick={() => setSelected(new Set())}>Clear</button>
          <button className="btn primary" disabled={!chosen.length} onClick={preview}>
            <IconTrash /> Move to Recycle Bin…
          </button>
        </div>
      )}

      {plan && (
        <ConfirmDialog
          title="Move to the Recycle Bin?"
          confirmLabel={unackedCount(plan, acked) ? `Tick ${formatCount(unackedCount(plan, acked))} more to continue` : `Move ${formatBytes(plan.bytes)}`}
          confirmDisabled={plan.count === 0 || unackedCount(plan, acked) > 0}
          onConfirm={confirm}
          onCancel={() => setPlan(null)}
        >
          <p className="muted">
            {formatCount(plan.count)} {plan.count === 1 ? "item goes" : "items go"} to the Recycle Bin. Files that
            another program has open are skipped. Close your browser and other apps first to free the most.
          </p>
          <ImpactReview plan={plan} acked={acked}
            onAck={(path, on) => setAcked((prev) => { const n = new Set(prev); if (on) n.add(path); else n.delete(path); return n; })} />
          <div className="plan-list">
            {plan.items.map((it) => (
              <div key={it.path} className={"plan-item" + (it.ok ? "" : " blocked")}>
                <span className="ellipsis selectable" title={it.path}>{middleEllipsis(it.path, 70)}</span>
                <span>{it.ok ? formatBytes(it.size) : it.problem}</span>
              </div>
            ))}
          </div>
        </ConfirmDialog>
      )}

      {emptyBin && (
        <ConfirmDialog
          title={`Empty the Recycle Bin on ${emptyBin.path.slice(0, 2)}?`}
          confirmLabel="Empty for good"
          danger
          onConfirm={() => doEmptyBin(emptyBin)}
          onCancel={() => setEmptyBin(null)}
        >
          <p className="muted">
            This permanently deletes {formatBytes(emptyBin.size)} of files you already deleted. It is the one cleanup that
            can't be undone.
          </p>
        </ConfirmDialog>
      )}
      {ui}
    </>
  );
}

function GroupCard({ group, items, selected, onToggle, onReveal, onEmptyBin, onSettings }: {
  group: AdviceGroup;
  items: Suggestion[];
  selected: Set<string>;
  onToggle: (id: string, on: boolean) => void;
  onReveal: (path: string) => void;
  onEmptyBin: (s: Suggestion) => void;
  onSettings: (page: SettingsPage) => void;
}) {
  const [open, setOpen] = useState(items.length <= 8);
  const shown = open ? items : items.slice(0, 8);
  // "Select all" never ticks something that breaks: those are picked one by one
  const selectable = items.filter((i) => i.fix === "recycle" && i.impact?.severity !== "breaks");
  const allOn = selectable.length > 0 && selectable.every((i) => selected.has(i.id));
  const elsewhere = group.id === "elsewhere";

  return (
    <section className="glass card" aria-label={group.title}>
      <div className="card-head">
        <div style={{ display: "flex", gap: 12, alignItems: "flex-start" }}>
          {selectable.length > 0 && (
            <input type="checkbox" className="group-check" checked={allOn} aria-label={`Select all in ${group.title}`}
              onChange={(e) => selectable.forEach((i) => onToggle(i.id, e.target.checked))} />
          )}
          <div>
            <h2 className="card-title">{group.title}</h2>
            <div className="card-sub">{group.blurb}</div>
          </div>
        </div>
        <div className="group-size">{formatBytes(group.size)}</div>
      </div>
      <div className="sugg-list">
        {shown.map((s) => {
          const page = settingsPageFor(s);
          return (
            <div key={s.id} className={"sugg" + (selected.has(s.id) ? " on" : "")}>
              {s.fix === "recycle" ? (
                <input type="checkbox" checked={selected.has(s.id)} aria-label={`Select ${s.name}`}
                  onChange={(e) => onToggle(s.id, e.target.checked)} />
              ) : <span />}
              <div className="sugg-main">
                <div className="sugg-title">
                  <span className="primary">{s.owner && s.owner !== "You" && !elsewhere ? `${s.owner}: ` : ""}{s.name}</span>
                  <RiskBadge risk={s.risk} />
                </div>
                <div className="sugg-path selectable" title={s.path}>{middleEllipsis(s.path, 90)}</div>
                <div className="sugg-reason">
                  {s.reason}
                  {s.modified > 0 && !elsewhere && <span className="muted"> Last changed {formatAgo(s.modified)}.</span>}
                </div>
                {s.fix === "recycle" && <ImpactLine impact={s.impact} />}
              </div>
              <div className="sugg-size">{formatBytes(s.size)}</div>
              <div className="sugg-actions">
                {s.fix === "empty-bin" && <button className="btn small danger" onClick={() => onEmptyBin(s)}>Empty…</button>}
                {page && <button className="btn small" onClick={() => onSettings(page)}>
                  {page === "apps" ? "Installed apps" : "Open settings"}</button>}
                <RevealButton onReveal={() => onReveal(s.path)} />
              </div>
            </div>
          );
        })}
      </div>
      {items.length > 8 && (
        <button className="btn ghost small" style={{ marginTop: 8 }} onClick={() => setOpen(!open)}>
          {open ? "Show fewer" : `Show all ${items.length}`}
        </button>
      )}
    </section>
  );
}

function DuplicatesCard({ group, onOpen }: { group: AdviceGroup; onOpen: () => void }) {
  return (
    <section className="glass card" aria-label={group.title}>
      <div className="card-head" style={{ marginBottom: 0 }}>
        <div>
          <h2 className="card-title">{group.title}</h2>
          <div className="card-sub">{group.blurb} DiskTree compares file contents, so only true copies are listed.</div>
        </div>
        <button className="btn" onClick={onOpen}><IconCopy /> Find duplicates</button>
      </div>
    </section>
  );
}
