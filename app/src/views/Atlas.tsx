import { useCallback, useEffect, useLayoutEffect, useMemo, useRef, useState, type CSSProperties, type ReactNode } from "react";
import { useApp, type View } from "../state";
import type { Advice, Classification, FileItem, Impact, RecyclePlan } from "../lib/types";
import {
  cards, fan, folderData, folderId, focusKey, graphData, growthOf, sweep, within,
  type AData, type AGroup, type ANode, type Focus, type Growth,
} from "../lib/atlas";
import { formatAgo, formatBytes, formatCount, formatPct, middleEllipsis } from "../lib/format";
import { FILE_TINT, OTHER_COLOR, ROLE_COLORS, rankColor } from "../lib/colors";
import { exitFullscreen, toggleFullscreen } from "../lib/platform";
import { setPendingQuestion } from "../lib/pendingQuestion";
import { ConfirmDialog, ImpactDetails, ImpactReview, unackedCount, useActionRunner } from "../components/actions";
import { Donut, Figure } from "../components/Charts";
import {
  IconArrowRight, IconBroom, IconClose, IconFile, IconFolder, IconReveal, IconSearch, IconShield, IconStack, IconTrash, IconTrend, IconUp,
} from "../components/Icons";

// ── Opening the Atlas from other pages ──

let startFocus: Focus | null = null;
let returnTo: View = "overview";

/** Opens the Atlas, optionally centred on a folder path or graph id. */
export function openAtlas(go: (v: View) => void, from: View, focus?: Focus) {
  startFocus = focus ?? null;
  returnTo = from === "atlas" ? "overview" : from;
  go("atlas");
}

const KIND_LABEL: Record<string, string> = {
  folder: "Folder", file: "File", other: "Small items", owner: "App", project: "Project", role: "Role", category: "Type of file",
};

function colorOf(n: ANode, i = 0): string {
  if (n.kind === "file") return FILE_TINT;
  if (n.kind === "other") return OTHER_COLOR;
  if (n.kind === "role") return ROLE_COLORS[n.role ?? "unknown"] ?? OTHER_COLOR;
  return rankColor(i);
}

const CARD_ICON: Record<AGroup["id"], ReactNode> = {
  up: <IconUp />, inside: <IconFolder />, keeps: <IconFolder />, folders: <IconFolder />, files: <IconFile />,
  clean: <IconBroom />, grew: <IconTrend />, partof: <IconStack />, what: <IconShield />,
};

const DAY = 86400;

/**
 * The Atlas: a map of everything DiskTree knows, read left to right. What
 * you're looking at is the orb; beside it are the ways into it (contents,
 * biggest files, what can be cleaned, what grew, what it belongs to), and the
 * chosen one fans out into its items. Click an item to fly there, plan what
 * to remove and see the drive change before anything is touched.
 */
export function AtlasView() {
  const { api, result, go, actionsGen, notify, reveal } = useApp();
  const scanRoot = result?.scan_path ?? "";
  const first = useMemo<Focus>(() => startFocus ?? { kind: "folder", path: scanRoot }, []); // eslint-disable-line react-hooks/exhaustive-deps
  const [hist, setHist] = useState<{ list: Focus[]; i: number }>({ list: [first], i: 0 });
  const focus = hist.list[hist.i];
  const [data, setData] = useState<AData | null>(null);
  const [error, setError] = useState<string | null>(null);
  const [loading, setLoading] = useState(false);
  const [hover, setHover] = useState<string | null>(null);
  const [picked, setPicked] = useState<ANode | null>(null);
  const [open, setOpen] = useState<AGroup["id"] | null>(null);
  const [plan, setPlan] = useState<ANode[]>([]);
  const [full, setFull] = useState(false);
  const [growth, setGrowth] = useState<Growth | null>(null);
  const [advice, setAdvice] = useState<Advice | null>(null);
  const [files, setFiles] = useState<FileItem[]>([]);

  // What can be cleaned and the biggest files, for their cards
  useEffect(() => {
    if (!result) return;
    let live = true;
    api.advice().then((a) => live && setAdvice(a)).catch(() => {});
    api.topFiles(400).then((f) => live && setFiles(f)).catch(() => {});
    return () => { live = false; };
  }, [api, result, actionsGen]);

  // Changes since the latest snapshot of this scan, for the "Grew" card
  useEffect(() => {
    if (!result) return;
    let live = true;
    (async () => {
      const snaps = await api.snapshots().catch(() => []);
      const root = result.scan_path.toLowerCase().replace(/\\$/, "");
      const same = snaps.filter((s) => s.scan_path.toLowerCase().replace(/\\$/, "") === root && s.created_at < result.finished_at - 30)
        .sort((a, b) => b.created_at - a.created_at)[0];
      if (!same) { if (live) setGrowth(null); return; }
      const d = await api.diff(same.id, 4000).catch(() => null);
      if (!d || !live) return;
      const base = d.scan_path.replace(/\\$/, "") + "\\";
      const files = [...d.added, ...d.removed, ...d.grown, ...d.shrunk]
        .map((x) => ({ path: (base + x.path).toLowerCase(), delta: x.delta }));
      setGrowth({ since: same.created_at, files });
    })();
    return () => { live = false; };
  }, [api, result]);

  const navigate = useCallback((f: Focus) => {
    setHist((h) => {
      if (focusKey(h.list[h.i]) === focusKey(f)) return h;
      const list = [...h.list.slice(0, h.i + 1), f].slice(-60);
      return { list, i: list.length - 1 };
    });
  }, []);
  const back = useCallback(() => setHist((h) => (h.i > 0 ? { ...h, i: h.i - 1 } : h)), []);
  const forward = useCallback(() => setHist((h) => (h.i < h.list.length - 1 ? { ...h, i: h.i + 1 } : h)), []);
  const upNode = data?.groups.find((g) => g.id === "up")?.nodes[0];
  const up = useCallback(() => { if (upNode?.focus) navigate(upNode.focus); }, [upNode, navigate]);
  const close = useCallback(() => { exitFullscreen(); go(returnTo); }, [go]);

  // Load what surrounds the focus
  useEffect(() => {
    let live = true;
    setLoading(true);
    setError(null);
    setPicked(null);
    const total = result?.total_size ?? 0;
    const load = focus.kind === "folder"
      ? Promise.all([
          api.node(focus.path, 1, 80),
          api.graphNode(folderId(focus.path), 30).catch(() => null),
        ]).then(([n, g]) => folderData(n, g, total))
      : api.graphNode(focus.id, 60).then((d) => graphData(d, total));
    load.then((d) => { if (live) { setData(d); setOpen(null); setLoading(false); } })
      .catch((e) => { if (live) { setError(e?.message ?? String(e)); setLoading(false); } });
    return () => { live = false; };
  }, [api, focus, result, actionsGen]);

  // Keyboard: back, forward, up, close, full screen
  useEffect(() => {
    const onKey = (e: KeyboardEvent) => {
      const typing = (e.target as HTMLElement)?.closest?.("input, textarea");
      if (typing) { if (e.key === "Escape") (e.target as HTMLElement).blur(); return; }
      if (e.key === "Escape") { if (document.querySelector(".overlay")) return; e.preventDefault(); close(); }
      else if (e.key === "Backspace" || (e.altKey && e.key === "ArrowLeft")) { e.preventDefault(); back(); }
      else if (e.altKey && e.key === "ArrowRight") { e.preventDefault(); forward(); }
      else if (e.key === "u" || e.key === "U" || (e.altKey && e.key === "ArrowUp")) { e.preventDefault(); up(); }
      else if (e.key === "f" || e.key === "F") { e.preventDefault(); toggleFullscreen().then(setFull); }
    };
    window.addEventListener("keydown", onKey);
    return () => window.removeEventListener("keydown", onKey);
  }, [back, forward, up, close]);

  useEffect(() => () => { exitFullscreen(); }, []);

  const inPlan = (n: ANode) => plan.some((p) => p.key === n.key);
  const togglePlan = (n: ANode) => setPlan((p) => (p.some((x) => x.key === n.key) ? p.filter((x) => x.key !== n.key) : [...p, n]));

  const groups = useMemo<AGroup[]>(() => {
    if (!data) return [];
    const path = data.center.kind === "folder" ? data.center.path : undefined;
    if (!path) return cards(data);
    const clean = within("clean", "Can be cleaned", path, (advice?.items ?? []).filter((x) => x.size > 0).map((x): ANode => ({
      key: "clean:" + x.path.toLowerCase(), focus: null, name: x.name, size: x.size, kind: x.is_dir ? "folder" : "file", path: x.path, modified: x.modified,
    })));
    const big = within("files", "Largest files", path, files.map((x): ANode => ({
      key: "file:" + x.path.toLowerCase(), focus: null, name: x.name, size: x.size, kind: "file", path: x.path, modified: x.modified,
    })));
    big.hidden = 0; // "largest" is a top list, not a count of every file
    const inside = data.groups.find((g) => g.id === "inside")?.nodes ?? [];
    const grewNodes = growth ? inside.filter((n) => n.path && n.kind === "folder" && growthOf(growth, n.path) > 0)
      .sort((a, b) => growthOf(growth, b.path!) - growthOf(growth, a.path!)) : [];
    const grew: AGroup = { id: "grew", title: "Grew since snapshot", inward: true, nodes: grewNodes, hidden: 0, hiddenSize: 0 };
    return cards(data, [big, clean, grew]);
  }, [data, advice, files, growth]);
  const current = groups.find((g) => g.id === open) ?? groups[0] ?? null;

  if (!result) {
    return (
      <div className="atlas">
        <div className="atlas-empty">
          <h1>Atlas</h1>
          <p className="muted">Scan a drive or a folder first. The Atlas is built from the scan, on this PC.</p>
          <button className="btn primary" onClick={() => go("home")}>Choose what to scan</button>
        </div>
      </div>
    );
  }

  const shown = picked ?? data?.center ?? null;

  return (
    <div className="atlas" aria-label="Atlas">
      <AtlasBar
        canBack={hist.i > 0} canForward={hist.i < hist.list.length - 1} canUp={!!upNode?.focus}
        onBack={back} onForward={forward} onUp={up} onClose={close}
        full={full} onFull={() => toggleFullscreen().then(setFull)}
        trail={hist.list.slice(Math.max(0, hist.i - 4), hist.i + 1)} names={data}
        onJump={navigate}
      />
      <div className="atlas-body">
        <div className="atlas-stage">
          {error ? (
            <div className="atlas-msg"><b>Couldn't open this.</b> <span className="muted">{error}</span>
              <button className="btn small" onClick={back}>Go back</button></div>
          ) : data ? (
            <Stage key={data.center.key} data={data} groups={groups} current={current} onGroup={(id) => { setOpen(id); setPicked(null); }}
              hover={hover} setHover={setHover} picked={picked?.key ?? null} plan={plan} loading={loading} growth={growth}
              onNode={(n) => (n.focus ? navigate(n.focus) : setPicked((p) => (p?.key === n.key ? null : n)))} />
          ) : <div className="atlas-msg muted">Opening…</div>}
        </div>
        {data && shown && (
          <Panel key={shown.key} n={shown} total={data.total} inPlan={inPlan(shown)}
            grew={growth && shown.path && shown.kind === "folder" ? growthOf(growth, shown.path) : null}
            onPlan={() => togglePlan(shown)} onReveal={reveal} onClose={picked ? () => setPicked(null) : undefined}
            onAsk={(q) => { setPendingQuestion(q); exitFullscreen(); go("ask"); }} />
        )}
      </div>
      <PlanTray plan={plan} onRemove={(n) => togglePlan(n)} onClear={() => setPlan([])}
        volume={result.volume} onDone={() => { setPlan([]); notify("Done. You can undo it in Activity."); }} />
    </div>
  );
}

// ── Top bar ──

function AtlasBar({ canBack, canForward, canUp, onBack, onForward, onUp, onClose, full, onFull, trail, names, onJump }: {
  canBack: boolean; canForward: boolean; canUp: boolean;
  onBack: () => void; onForward: () => void; onUp: () => void; onClose: () => void;
  full: boolean; onFull: () => void;
  trail: Focus[]; names: AData | null; onJump: (f: Focus) => void;
}) {
  const label = (f: Focus) => {
    if (names && focusKey(f) === names.center.key) return names.center.name;
    if (f.kind === "folder") return f.path.replace(/\\$/, "").split("\\").pop() || f.path;
    return f.id.replace(/^[a-z]+:/, "");
  };
  return (
    <header className="atlas-bar">
      <div className="atlas-nav">
        <button className="btn small icon" onClick={onBack} disabled={!canBack} title="Back (Backspace)" aria-label="Back"><IconArrowRight style={{ transform: "scaleX(-1)" }} /></button>
        <button className="btn small icon" onClick={onForward} disabled={!canForward} title="Forward (Alt+Right)" aria-label="Forward"><IconArrowRight /></button>
        <button className="btn small" onClick={onUp} disabled={!canUp} title="Up one level (U)"><IconUp /> Up</button>
      </div>
      <nav className="atlas-trail" aria-label="Where you've been">
        {trail.map((f, i) => (
          <span key={focusKey(f) + i}>
            {i > 0 && <span className="atlas-sep">/</span>}
            <button className={"atlas-crumb" + (i === trail.length - 1 ? " on" : "")} onClick={() => onJump(f)}>
              {middleEllipsis(label(f), 26)}
            </button>
          </span>
        ))}
      </nav>
      <AtlasSearch onPick={onJump} />
      <button className="btn small" onClick={onFull} title="Full screen (F)">{full ? "Exit full screen" : "Full screen"}</button>
      <button className="btn small icon" onClick={onClose} title="Close (Esc)" aria-label="Close the Atlas"><IconClose /></button>
    </header>
  );
}

function AtlasSearch({ onPick }: { onPick: (f: Focus) => void }) {
  const { api } = useApp();
  const [q, setQ] = useState("");
  const [hits, setHits] = useState<{ key: string; name: string; sub: string; focus: Focus }[] | null>(null);
  useEffect(() => {
    const t = q.trim();
    if (t.length < 2) { setHits(null); return; }
    let live = true;
    const h = window.setTimeout(async () => {
      const [g, s] = await Promise.all([api.graphSearch(t, "", 6).catch(() => null), api.search(t, 8).catch(() => null)]);
      if (!live) return;
      const list: { key: string; name: string; sub: string; focus: Focus }[] = [];
      for (const n of g?.nodes ?? []) {
        const focus: Focus = n.kind === "folder" && n.path ? { kind: "folder", path: n.path } : { kind: "graph", id: n.id };
        list.push({ key: focusKey(focus), name: n.name, sub: `${KIND_LABEL[n.kind] ?? n.kind} · ${formatBytes(n.size)}`, focus });
      }
      for (const d of s?.dirs ?? []) {
        const focus: Focus = { kind: "folder", path: d.path };
        if (!list.some((x) => x.key === focusKey(focus))) list.push({ key: focusKey(focus), name: d.name, sub: `Folder · ${formatBytes(d.size)}`, focus });
      }
      setHits(list.slice(0, 10));
    }, 160);
    return () => { live = false; window.clearTimeout(h); };
  }, [api, q]);
  return (
    <div className="atlas-search">
      <IconSearch />
      <input value={q} onChange={(e) => setQ(e.target.value)} placeholder="Fly to an app, project or folder" aria-label="Fly to" />
      {hits && (
        <div className="atlas-hits" role="listbox">
          {hits.length === 0 ? <div className="atlas-hit muted">Nothing found</div> : hits.map((h) => (
            <button key={h.key} className="atlas-hit" role="option" aria-selected={false}
              onClick={() => { onPick(h.focus); setQ(""); setHits(null); }}>
              <b>{h.name}</b><span>{h.sub}</span>
            </button>
          ))}
        </div>
      )}
    </div>
  );
}

// ── The map ──

function useSize<T extends HTMLElement>() {
  const ref = useRef<T>(null);
  const [size, setSize] = useState({ w: 900, h: 600 });
  useLayoutEffect(() => {
    const el = ref.current;
    if (!el) return;
    const read = () => setSize({ w: el.clientWidth, h: el.clientHeight });
    const ro = new ResizeObserver(read);
    ro.observe(el);
    read();
    return () => ro.disconnect();
  }, []);
  return { ref, ...size };
}

function Stage({ data, groups, current, onGroup, hover, setHover, picked, plan, loading, growth, onNode }: {
  data: AData; groups: AGroup[]; current: AGroup | null; onGroup: (id: AGroup["id"]) => void;
  hover: string | null; setHover: (k: string | null) => void; picked: string | null; plan: ANode[]; loading: boolean;
  growth: Growth | null; onNode: (n: ANode) => void;
}) {
  const { ref, w, h } = useSize<HTMLDivElement>();
  const [scroll, setScroll] = useState(0);
  const wheel = useRef(0);
  const nodes = current?.nodes ?? [];
  const f = fan(nodes.length, scroll, w, h);
  const first = f.slots[0]?.index ?? 0;
  const planned = new Set(plan.map((p) => p.key));
  const now = Date.now() / 1000;

  useEffect(() => { setScroll(0); wheel.current = 0; }, [current?.id]);
  const move = (by: number) => setScroll(Math.min(f.maxScroll, Math.max(0, first + by)));

  const { orb, card } = f;
  const colH = groups.length * card.h + (groups.length - 1) * card.gap;
  const cardY = (i: number) => orb.y - colH / 2 + i * (card.h + card.gap) + card.h / 2;
  const at = groups.findIndex((g) => g.id === current?.id);
  const hub = { x: card.x + card.w, y: at >= 0 ? cardY(at) : orb.y };
  const share = data.total ? data.center.size / data.total : 0;
  const biggest = Math.max(1, ...nodes.map((n) => n.size));

  return (
    <div ref={ref} className={"atlas-canvas" + (loading ? " loading" : "")}
      onWheel={(e) => {
        wheel.current += e.deltaY;
        const step = Math.trunc(wheel.current / 50);
        if (step) { wheel.current -= step * 50; move(step); }
      }}>
      <svg width={w} height={h} className="atlas-svg" aria-hidden>
        {groups.map((g, i) => (
          <path key={g.id} className={"atlas-stem" + (i === at ? " on" : "")} d={sweep(orb.x + orb.r + 8, orb.y, card.x, cardY(i))} />
        ))}
        {f.slots.map((s) => {
          const n = nodes[s.index];
          return (
            <path key={n.key} pathLength={1} className={"atlas-line" + (hover === n.key || picked === n.key ? " hot" : "") + (planned.has(n.key) ? " planned" : "")}
              d={sweep(hub.x, hub.y, s.x, s.y)}
              style={{ strokeWidth: 1.5 + 6 * (n.size / biggest), stroke: colorOf(n, s.index), opacity: s.fade * (hover && hover !== n.key ? 0.35 : 1), animationDelay: `${(s.index - first) * 14}ms` }} />
          );
        })}
      </svg>

      <div className="atlas-orb atlas-center" style={{ left: orb.x, top: orb.y }}>
        <Donut size={orb.r * 2 + 16} label={`${formatPct(share)} of this scan`}
          slices={[{ label: "This", value: share || 1, color: "var(--blue)" }, { label: "Rest", value: Math.max(0, 1 - (share || 1)), color: "var(--free)" }]}>
          <span className="donut-value"><Figure text={formatBytes(data.center.size)} /></span>
          {data.total > 0 && <span className="donut-label">{formatPct(share)} of scan</span>}
        </Donut>
      </div>
      <div className="atlas-orb-name" style={{ left: orb.x, top: orb.y + orb.r + 20, width: orb.r * 3.4 }}>
        <b>{middleEllipsis(data.center.name, 34)}</b>
        <span>{KIND_LABEL[data.center.kind] ?? ""}</span>
      </div>

      {groups.map((g, i) => (
        <button key={g.id} className={"atlas-card" + (i === at ? " on" : "")} aria-pressed={i === at} onClick={() => onGroup(g.id)}
          style={{ left: card.x, top: cardY(i) - card.h / 2, width: card.w, height: card.h, animationDelay: `${i * 45}ms` }}>
          {CARD_ICON[g.id]}
          <b>{formatCount(g.nodes.length + g.hidden)}</b>
          <span>{g.title}</span>
        </button>
      ))}

      {f.slots.map((s) => {
        const n = nodes[s.index];
        const grew = growth && n.path && n.kind === "folder" ? growthOf(growth, n.path) : 0;
        const today = !!n.modified && now - n.modified < DAY;
        return (
          <button key={n.key} className={"atlas-node" + (n.focus ? "" : " leaf") + (picked === n.key ? " picked" : "") + (planned.has(n.key) ? " planned" : "")}
            style={{ left: s.x, top: s.y, maxWidth: w - s.x - 8, opacity: s.fade, "--c": colorOf(n, s.index), animationDelay: `${120 + (s.index - first) * 14}ms` } as CSSProperties}
            onMouseEnter={() => setHover(n.key)} onMouseLeave={() => setHover(null)} onFocus={() => setHover(n.key)} onBlur={() => setHover(null)}
            onClick={() => { if (n.kind !== "other") { setHover(null); onNode(n); } }} title={n.path ?? n.note ?? n.name}>
            <i />
            <span className="atlas-node-name">{n.name}</span>
            <span className="atlas-node-facts">
              {n.size > 0 && <em>{formatBytes(n.size)}</em>}
              {grew !== 0 && <em className={grew > 0 ? "grew" : "shrank"}>{grew > 0 ? "+" : "−"}{formatBytes(Math.abs(grew))}</em>}
              {today && <em className="today">today</em>}
              {planned.has(n.key) && <em className="in-plan">in plan</em>}
            </span>
          </button>
        );
      })}

      {f.maxScroll > 0 && (
        <div className="atlas-count">
          <button onClick={() => move(-f.rows + 2)} disabled={first === 0} aria-label="Earlier items">↑</button>
          {first + 1}–{first + f.slots.length} of {formatCount(nodes.length)}{current && current.hidden > 0 ? ` (${formatCount(current.hidden)} smaller not shown)` : ""}
          <button onClick={() => move(f.rows - 2)} disabled={first >= f.maxScroll} aria-label="More items">↓</button>
        </div>
      )}
      {nodes.length === 0 && <div className="atlas-msg muted" style={{ left: "60%" }}>Nothing is connected to this.</div>}
    </div>
  );
}

// ── Details panel ──

function Panel({ n, total, inPlan, grew, onPlan, onReveal, onAsk, onClose }: {
  n: ANode; total: number; inPlan: boolean; grew: number | null;
  onPlan: () => void; onReveal: (p: string) => void; onAsk: (q: string) => void; onClose?: () => void;
}) {
  const { api, result } = useApp();
  const [cls, setCls] = useState<Classification | null>(null);
  const [impact, setImpact] = useState<Impact | null>(null);
  const [q, setQ] = useState("");
  const isPath = !!n.path && (n.kind === "folder" || n.kind === "file");
  const isRoot = isPath && (/^[a-z]:\\?$/i.test(n.path!) || n.path === result?.scan_path);

  useEffect(() => {
    if (!isPath) return;
    let live = true;
    api.classify(n.path!).then((c) => live && setCls(c)).catch(() => {});
    api.impact(n.path!).then((i) => live && setImpact(i)).catch(() => {});
    return () => { live = false; };
  }, [api, n.path, isPath]);

  const role = cls && cls.role !== "unknown" ? cls.role_label : "";

  return (
    <aside className="atlas-panel" aria-label="Details">
      <div className="atlas-panel-scroll">
        <div className="atlas-panel-kind">
          <span>{KIND_LABEL[n.kind] ?? ""}{role ? `, ${role.toLowerCase()}` : ""}</span>
          {onClose && <button className="link" onClick={onClose}>Back to folder</button>}
        </div>
        <h2 className={"atlas-panel-name" + (n.name.length > 26 ? " long" : "")}>{n.name}</h2>
        {n.path && <div className="atlas-panel-path mono selectable" title={n.path}>{n.path}</div>}

        {isPath && !isRoot && (
          <div className={"atlas-impact " + (impact?.severity ?? "")}>
            <h3>If you remove it</h3>
            {impact ? <><p>{impact.headline}</p><ImpactDetails impact={impact} /></> : <p className="muted">Checking…</p>}
          </div>
        )}

        {isPath && (
          <div className="atlas-actions">
            <button className="btn small" onClick={() => onReveal(n.path!)}><IconReveal /> Show in File Explorer</button>
            {!isRoot && (
              <button className={"btn small" + (inPlan ? " danger" : "")} onClick={onPlan}>
                <IconTrash /> {inPlan ? "Take out of the plan" : "Add to the removal plan"}
              </button>
            )}
          </div>
        )}

        <div className="atlas-tiles">
          <Tile label="Size" value={formatBytes(n.size)} />
          <Tile label="Of this scan" value={total ? formatPct(n.size / total) : "–"} />
          {n.modified ? <Tile label="Last changed" value={formatAgo(n.modified)} small /> : null}
          {grew != null ? <Tile label="Since snapshot" value={grew === 0 ? "No change" : `${grew > 0 ? "+" : "−"}${formatBytes(Math.abs(grew))}`} small={grew === 0} /> : null}
        </div>

        {cls && (cls.owner || (cls.reason && cls.role !== "unknown")) && (
          <div className="atlas-what">
            <h3>What it is</h3>
            {cls.owner && <p>{cls.owner}</p>}
            {cls.reason && cls.role !== "unknown" && <p className="muted">{cls.reason}</p>}
          </div>
        )}
      </div>

      <form className="ask-bar small" onSubmit={(e) => {
        e.preventDefault();
        const about = n.path ?? n.name;
        onAsk(q.trim() ? `About ${about}: ${q.trim()}` : `What is ${about}, and is it safe to remove?`);
      }}>
        <input className="ask-bar-input" value={q} onChange={(e) => setQ(e.target.value)} placeholder="Is this safe to remove?" aria-label={`Ask about ${n.name}`} />
        <button className="ask-send" type="submit" aria-label="Ask DiskTree about it"><IconArrowRight /></button>
      </form>
    </aside>
  );
}

const Tile = ({ label, value, small }: { label: string; value: string; small?: boolean }) => (
  <div className={"atlas-tile" + (small ? " small" : "")}><b>{small ? value : <Figure text={value} />}</b><span>{label}</span></div>
);

// ── What-if: plan removals and see the drive before anything changes ──

function PlanTray({ plan, onRemove, onClear, volume, onDone }: {
  plan: ANode[]; onRemove: (n: ANode) => void; onClear: () => void;
  volume: { total: number; free: number; used: number } | null; onDone: () => void;
}) {
  const { api, notify } = useApp();
  const { run, ui } = useActionRunner();
  const [review, setReview] = useState<RecyclePlan | null>(null);
  const [acked, setAcked] = useState<Set<string>>(new Set());
  if (!plan.length) return ui;

  // Nested picks count once
  const paths = plan.map((p) => p.path!).filter(Boolean);
  const top = plan.filter((p) => !paths.some((q) => q !== p.path && p.path!.toLowerCase().startsWith(q.toLowerCase().replace(/\\?$/, "\\"))));
  const bytes = top.reduce((s, p) => s + p.size, 0);
  const freeAfter = volume ? volume.free + bytes : 0;

  const preview = async () => {
    try {
      setAcked(new Set());
      setReview(await api.recycle(top.map((p) => ({ path: p.path! })), true));
    } catch (e: any) { notify(e.message, true); }
  };
  const confirm = async () => {
    const items = top.map((p) => ({ path: p.path!, acknowledged: acked.has(p.path!) }));
    setReview(null);
    const job = await run("Moving to the Recycle Bin", () => api.recycle(items, false));
    if (job && job.result && job.result.state !== "failed") onDone();
  };

  return (
    <>
      <div className="atlas-tray" role="region" aria-label="Removal plan">
        <div className="atlas-tray-head">
          <b>Removal plan</b>
          <span className="muted">Nothing is touched until you review it.</span>
        </div>
        <div className="atlas-chips">
          {top.map((p) => (
            <span key={p.key} className="atlas-chip" title={p.path}>
              <IconFolder /> {middleEllipsis(p.name, 22)} <span className="muted">{formatBytes(p.size)}</span>
              <button aria-label={`Take ${p.name} out of the plan`} onClick={() => onRemove(p)}><IconClose /></button>
            </span>
          ))}
        </div>
        {volume && (
          <div className="atlas-gauge" title="The drive now, and after the plan">
            <div className="atlas-gauge-bar">
              <span className="used" style={{ width: `${((volume.used - bytes) / volume.total) * 100}%` }} />
              <span className="freed" style={{ width: `${(bytes / volume.total) * 100}%` }} />
            </div>
            <div className="atlas-gauge-text">
              <b>{formatBytes(bytes)}</b> freed · free space {formatBytes(volume.free)} → <b>{formatBytes(freeAfter)}</b>
            </div>
          </div>
        )}
        <button className="btn small ghost" onClick={onClear}>Clear</button>
        <button className="btn small primary" onClick={preview}>Review and remove…</button>
      </div>
      {review && (
        <ConfirmDialog
          title="Move to the Recycle Bin?"
          confirmLabel={unackedCount(review, acked) ? `Tick ${formatCount(unackedCount(review, acked))} more to continue` : `Move ${formatBytes(review.bytes)}`}
          confirmDisabled={review.count === 0 || unackedCount(review, acked) > 0}
          onConfirm={confirm} onCancel={() => setReview(null)}>
          <p className="muted">
            {formatCount(review.count)} {review.count === 1 ? "item goes" : "items go"} to the Recycle Bin. You can undo it in Activity.
          </p>
          <ImpactReview plan={review} acked={acked}
            onAck={(path, on) => setAcked((prev) => { const n = new Set(prev); if (on) n.add(path); else n.delete(path); return n; })} />
          <div className="plan-list">
            {review.items.map((it) => (
              <div key={it.path} className={"plan-item" + (it.ok ? "" : " blocked")}>
                <span className="ellipsis selectable" title={it.path}>{middleEllipsis(it.path, 70)}</span>
                <span>{it.ok ? formatBytes(it.size) : it.problem}</span>
              </div>
            ))}
          </div>
        </ConfirmDialog>
      )}
      {ui}
    </>
  );
}

