import { useCallback, useEffect, useMemo, useRef, useState } from "react";
import { useApp } from "../state";
import type { DuplicateGroup, DuplicatesResponse } from "../lib/types";
import { formatBytes, formatCount, formatDate, middleEllipsis } from "../lib/format";
import { Empty, PageHead, RevealButton, Stat } from "../components/common";
import { ConfirmDialog, useActionRunner } from "../components/actions";
import { IconCopy, IconTrash } from "../components/Icons";

const MIN_SIZES = [
  { label: "1 MB and up", value: 1024 ** 2 },
  { label: "10 MB and up", value: 10 * 1024 ** 2 },
  { label: "100 MB and up", value: 100 * 1024 ** 2 },
];

// The copy to keep by default: the oldest, which is usually the original
function defaultKeep(g: DuplicateGroup): string {
  return [...g.files].sort((a, b) => a.modified - b.modified || a.path.length - b.path.length)[0].path;
}

export function DuplicatesView() {
  const { api, result, generation, actionsGen, reveal, notify } = useApp();
  const [dup, setDup] = useState<DuplicatesResponse | null>(null);
  const [minSize, setMinSize] = useState(MIN_SIZES[0].value);
  const [keep, setKeep] = useState<Record<string, string>>({});
  const [included, setIncluded] = useState<Set<string>>(new Set());
  const [confirm, setConfirm] = useState(false);
  const timer = useRef<number | undefined>(undefined);
  const { run, ui } = useActionRunner();

  const load = useCallback(async () => {
    window.clearTimeout(timer.current);
    try {
      const d = await api.duplicates();
      setDup(d);
      if (d.state === "running") timer.current = window.setTimeout(load, 400);
    } catch (e: any) { notify(e.message, true); }
  }, [api, notify]);

  useEffect(() => { load(); return () => window.clearTimeout(timer.current); }, [load, generation, actionsGen]);

  // New results: keep the oldest copy of each group, include every group
  useEffect(() => {
    if (dup?.state !== "done") return;
    setKeep((prev) => {
      const next: Record<string, string> = {};
      for (const g of dup.groups) {
        const p = prev[g.hash];
        next[g.hash] = p && g.files.some((f) => f.path === p) ? p : defaultKeep(g);
      }
      return next;
    });
    setIncluded(new Set(dup.groups.map((g) => g.hash)));
  }, [dup]);

  const start = async () => {
    try { setDup(await api.findDuplicates(minSize)); load(); }
    catch (e: any) { notify(e.message, true); }
  };

  const toRemove = useMemo(() => {
    const out: { path: string; size: number }[] = [];
    for (const g of dup?.groups ?? []) {
      if (!included.has(g.hash)) continue;
      for (const f of g.files) if (f.path !== keep[g.hash]) out.push({ path: f.path, size: g.size });
    }
    return out;
  }, [dup, included, keep]);
  const removeBytes = toRemove.reduce((s, f) => s + f.size, 0);

  const doRemove = async () => {
    setConfirm(false);
    const items = toRemove.map((f) => ({ path: f.path }));
    const job = await run("Moving copies to the Recycle Bin", () =>
      api.recycle(items, false, `Removed ${items.length} duplicate ${items.length === 1 ? "copy" : "copies"}`));
    if (job?.result && job.result.state !== "failed")
      notify(`Freed ${formatBytes(job.result.bytes)}. You can undo this in Activity.`);
  };

  if (!result) return null;
  const running = dup?.state === "running";
  const pct = dup && dup.bytes_total ? Math.min(1, dup.bytes_done / dup.bytes_total) : 0;

  return (
    <>
      <PageHead
        title="Duplicate files"
        sub="Files with exactly the same content, found by comparing what's inside them, not just names. Only your own files are checked: apps and Windows keep identical copies on purpose."
      />
      <div className="page">
        <section className="glass card">
          <div className="card-head" style={{ marginBottom: running ? 14 : 0 }}>
            <div>
              <h2 className="card-title">{running ? "Comparing files…" : dup?.state === "done" ? "Search finished" : "Find duplicates"}</h2>
              <div className="card-sub">
                {running
                  ? `${formatBytes(dup!.bytes_done)} of ${formatBytes(dup!.bytes_total)} read. Most files never need reading: only same-size files are compared.`
                  : "Searches the current scan. Large drives can take a minute."}
              </div>
            </div>
            <div style={{ display: "flex", gap: 8 }}>
              <select className="input select" value={minSize} disabled={running}
                onChange={(e) => setMinSize(Number(e.target.value))} aria-label="Smallest file to compare">
                {MIN_SIZES.map((m) => <option key={m.value} value={m.value}>{m.label}</option>)}
              </select>
              {running
                ? <button className="btn" onClick={() => api.cancelDuplicates().then(load)}>Stop</button>
                : <button className="btn primary" onClick={start}><IconCopy /> {dup?.state === "done" ? "Search again" : "Find duplicates"}</button>}
            </div>
          </div>
          {running && <div className="progress"><span style={{ width: `${pct * 100}%` }} /></div>}
        </section>

        {dup?.state === "done" && (
          dup.count === 0 ? (
            <section className="glass card">
              <Empty icon={<IconCopy />} title="No duplicates found">
                <p>None of your files {MIN_SIZES.find((m) => m.value === minSize)?.label.replace(" and up", " or larger")} are stored twice.</p>
              </Empty>
            </section>
          ) : (
            <>
              <div className="stats">
                <Stat label="Wasted by copies" value={formatBytes(dup.wasted)} accent note={`${formatCount(dup.count)} ${dup.count === 1 ? "set" : "sets"} of identical files`} />
                <Stat label="Selected to remove" value={formatBytes(removeBytes)} note={`${formatCount(toRemove.length)} copies`} />
              </div>
              {dup.groups.map((g) => (
                <section key={g.hash} className={"glass card dup-group" + (included.has(g.hash) ? "" : " off")}>
                  <div className="card-head">
                    <label className="check">
                      <input type="checkbox" checked={included.has(g.hash)} onChange={(e) => setIncluded((prev) => {
                        const next = new Set(prev);
                        if (e.target.checked) next.add(g.hash); else next.delete(g.hash);
                        return next;
                      })} />
                      <span><b>{g.files[0].name}</b> · {g.files.length} copies of {formatBytes(g.size)}</span>
                    </label>
                    <span className="group-size">{formatBytes(g.wasted)} wasted</span>
                  </div>
                  {g.files.map((f) => (
                    <div key={f.path} className={"dup-file" + (keep[g.hash] === f.path ? " keep" : "")}>
                      <label className="check">
                        <input type="radio" name={g.hash} checked={keep[g.hash] === f.path}
                          onChange={() => setKeep((k) => ({ ...k, [g.hash]: f.path }))} />
                        <span className="selectable" title={f.path}>{middleEllipsis(f.path, 90)}</span>
                      </label>
                      <span className="muted">{keep[g.hash] === f.path ? "Keep" : "Remove"} · {formatDate(f.modified)}</span>
                      <RevealButton onReveal={() => reveal(f.path)} />
                    </div>
                  ))}
                </section>
              ))}
            </>
          )
        )}
      </div>

      {dup?.state === "done" && dup.count > 0 && (
        <div className="action-bar glass" role="region" aria-label="Selected copies">
          <span className="grow"><b>{formatCount(toRemove.length)}</b> copies · <b>{formatBytes(removeBytes)}</b>. One copy of each file is always kept.</span>
          <button className="btn primary" disabled={!toRemove.length} onClick={() => setConfirm(true)}>
            <IconTrash /> Remove copies…
          </button>
        </div>
      )}

      {confirm && (
        <ConfirmDialog
          title="Remove the extra copies?"
          confirmLabel={`Move ${formatBytes(removeBytes)} to the Recycle Bin`}
          onConfirm={doRemove}
          onCancel={() => setConfirm(false)}
        >
          <p className="muted">
            {formatCount(toRemove.length)} copies go to the Recycle Bin. The copy marked "Keep" in each set stays where
            it is. You can undo this in Activity.
          </p>
        </ConfirmDialog>
      )}
      {ui}
    </>
  );
}
