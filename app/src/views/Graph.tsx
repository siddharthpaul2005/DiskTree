import { useEffect, useMemo, useState } from "react";
import { useApp } from "../state";
import type { GraphDetail, GraphNode, GraphOverview, Impact, NodeKind } from "../lib/types";
import { formatAgo, formatBytes, formatCount, formatPct, middleEllipsis } from "../lib/format";
import { OTHER_COLOR, ROLE_COLORS, rankColor } from "../lib/colors";
import { Empty, LoadError, Loading, PageHead, RevealButton, Stat } from "../components/common";
import { ImpactLine, RiskBadge } from "../components/actions";
import { FolderGuessButton } from "../components/AiAssist";
import { IconArrowRight, IconFolder, IconGraph, IconSearch, IconStack } from "../components/Icons";
import { openAtlas } from "./Atlas";
import type { Focus } from "../lib/atlas";

/** A graph id as an Atlas focus: folders open by path, so their contents show too. */
function toFocus(id: string, path?: string): Focus {
  if (id.startsWith("folder:")) return { kind: "folder", path: path || id.slice(7) };
  return { kind: "graph", id };
}

type Tab = "owner" | "project" | "folder";

const TABS: { id: Tab; title: string; empty: string }[] = [
  { id: "owner", title: "Apps", empty: "No app's folders were recognised in this scan." },
  { id: "project", title: "Projects", empty: "No code projects with build output were found in this scan." },
  { id: "folder", title: "Folders", empty: "No labelled folders of 1 MB or more." },
];

const KIND_LABEL: Record<NodeKind, string> = {
  owner: "App", project: "Project", folder: "Folder", role: "Role", category: "Type of file",
};

/** How a neighbour is connected, read from the selected item's side. */
function relLabel(rel: string | undefined, outgoing: boolean): string {
  switch (rel) {
    case "owns": return outgoing ? "Folders it keeps" : "Kept by";
    case "builds": return outgoing ? "Build output it makes" : "Made by the project";
    case "inside": return outgoing ? "Labelled folders inside" : "Inside";
    case "has_role": return outgoing ? "Role" : "Folders with this role";
    case "in_category": return outgoing ? "Type of files" : "Folders of this type";
    default: return rel ?? "";
  }
}

function colorOf(n: GraphNode, i: number): string {
  if (n.kind === "folder") return ROLE_COLORS[n.role ?? "unknown"] ?? OTHER_COLOR;
  if (n.kind === "role") return ROLE_COLORS[n.id.slice(5)] ?? OTHER_COLOR;
  return rankColor(i);
}

/**
 * "What's using my space": the knowledge graph as lists. Pick an app, a
 * project or a folder to see everything it is connected to, and follow the
 * links from there.
 */
export function GraphView() {
  const { result, go } = useApp();
  if (!result) {
    return (
      <>
        <PageHead title="Knowledge graph" sub="See which app or project each folder belongs to." />
        <div className="page">
          <section className="glass card">
            <Empty icon={<IconGraph />} title="Scan a drive to build the graph">
              DiskTree builds the graph from a scan, on this PC.{" "}
              <button className="link" onClick={() => go("home")}>Choose a drive or folder to scan</button>.
            </Empty>
          </section>
        </div>
      </>
    );
  }
  return <GraphPage />;
}

function GraphPage() {
  const { api, generation, actionsGen, go } = useApp();
  const [ov, setOv] = useState<GraphOverview | null>(null);
  const [error, setError] = useState<string | null>(null);
  const [attempt, setAttempt] = useState(0);
  const [tab, setTab] = useState<Tab>("owner");
  const [query, setQuery] = useState("");
  const [found, setFound] = useState<GraphNode[] | null>(null);
  const [trail, setTrail] = useState<string[]>([]);

  useEffect(() => {
    let live = true;
    setError(null);
    api.graph().then((o) => {
      if (!live) return;
      setOv(o);
      const first = o.owners[0] ?? o.projects[0] ?? o.folders[0];
      setTrail(first ? [first.id] : []);
      setTab(o.owners.length ? "owner" : o.projects.length ? "project" : "folder");
    }).catch((e) => live && setError(e?.message ?? String(e)));
    return () => { live = false; };
  }, [api, generation, actionsGen, attempt]);

  // Search across the whole graph, not only the top lists
  useEffect(() => {
    const q = query.trim();
    if (!q) { setFound(null); return; }
    let live = true;
    const t = window.setTimeout(() => {
      api.graphSearch(q, tab, 40).then((r) => live && setFound(r.nodes)).catch(() => live && setFound([]));
    }, 180);
    return () => { live = false; window.clearTimeout(t); };
  }, [api, query, tab]);

  const list = found ?? (ov ? (tab === "owner" ? ov.owners : tab === "project" ? ov.projects : ov.folders) : []);
  const selected = trail[trail.length - 1] ?? null;
  const open = (id: string) => setTrail((t) => (t[t.length - 1] === id ? t : [...t, id].slice(-12)));
  const pick = (id: string) => setTrail([id]);

  return (
    <>
      <PageHead
        title="Knowledge graph"
        sub="See which app or project each folder belongs to."
      />
      <div className="page">
        {error ? <LoadError message={error} onRetry={() => setAttempt((a) => a + 1)} /> : !ov ? <Loading /> : (
          <>
            {ov.stale && (
              <div className="banner" role="status">
                <span className="grow">Some folders were removed since this scan. Sizes may be out of date until you scan again.</span>
              </div>
            )}
            <div className="stats">
              <Stat label="Apps found" value={formatCount(ov.counts.owners)} note="with folders of 1 MB or more" />
              <Stat label="Projects" value={formatCount(ov.counts.projects)} note="with build output" />
              <Stat label="Labelled folders" value={formatCount(ov.counts.folders)} />
              <Stat label="Scanned" value={formatBytes(ov.total_size)} note={middleEllipsis(ov.scan_path, 34)} accent />
            </div>

            <button className="atlas-cta" onClick={() => openAtlas(go, "graph", selected ? toFocus(selected) : undefined)}>
              <span className="atlas-cta-mark"><IconGraph /></span>
              <span className="atlas-cta-text">
                <b>Open the Atlas</b>
                <span>Fly through your drive: every app, project and folder with what it keeps, what it is and what removing it would do.</span>
              </span>
              <span className="atlas-cta-go">Enter <IconArrowRight /></span>
            </button>

            {ov.roles.length > 0 && <RoleStrip roles={ov.roles} total={ov.total_size} onPick={pick} active={selected} />}

            <div className="graph-split">
              <section className="glass card graph-list">
                <div className="card-head">
                  <div className="tabs" role="tablist">
                    {TABS.map((t) => (
                      <button key={t.id} role="tab" aria-selected={tab === t.id}
                        className={"tab" + (tab === t.id ? " active" : "")} onClick={() => setTab(t.id)}>
                        {t.title}
                        <span className="count">{formatCount(t.id === "owner" ? ov.counts.owners : t.id === "project" ? ov.counts.projects : ov.counts.folders)}</span>
                      </button>
                    ))}
                  </div>
                </div>
                <label className="graph-search">
                  <IconSearch />
                  <input className="input" value={query} placeholder={`Find ${TABS.find((t) => t.id === tab)!.title.toLowerCase()} by name or path`}
                    onChange={(e) => setQuery(e.target.value)} aria-label="Find in the graph" />
                </label>
                {list.length === 0 ? (
                  <Empty icon={<IconGraph />} title={found ? "Nothing matches" : "Nothing here yet"}>
                    {found ? "Try part of the name or the path." : TABS.find((t) => t.id === tab)!.empty}
                  </Empty>
                ) : (
                  <NodeList nodes={list} selected={selected} onPick={pick} total={ov.total_size} />
                )}
              </section>

              <section className="glass card graph-detail">
                {selected ? (
                  <NodeDetail id={selected} trail={trail} onOpen={open} onBack={(i) => setTrail((t) => t.slice(0, i + 1))} total={ov.total_size} />
                ) : (
                  <Empty icon={<IconStack />} title="Pick something on the left">Its folders, projects and role show here.</Empty>
                )}
              </section>
            </div>
          </>
        )}
      </div>
    </>
  );
}

function RoleStrip({ roles, total, onPick, active }: { roles: GraphNode[]; total: number; onPick: (id: string) => void; active: string | null }) {
  const shown = roles.filter((r) => r.size > 0).sort((a, b) => b.size - a.size);
  const sum = shown.reduce((s, r) => s + r.size, 0) || 1;
  return (
    <section className="glass card">
      <div className="card-head">
        <div>
          <h2 className="card-title">What the space is for</h2>
          <div className="card-sub">Labelled folders by role. Click one to see its biggest folders.</div>
        </div>
      </div>
      <div className="strip graph-strip" role="list">
        {shown.map((r) => (
          <button key={r.id} role="listitem" title={`${r.name}: ${formatBytes(r.size)}`}
            className={"graph-strip-seg" + (active === r.id ? " on" : "")}
            style={{ flexGrow: r.size, flexBasis: 0, background: ROLE_COLORS[r.id.slice(5)] ?? OTHER_COLOR }}
            onClick={() => onPick(r.id)} aria-label={`${r.name}, ${formatBytes(r.size)}`} />
        ))}
      </div>
      <div className="role-grid">
        {shown.map((r) => (
          <button key={r.id} className="role-key" onClick={() => onPick(r.id)}>
            <span className="swatch" style={{ background: ROLE_COLORS[r.id.slice(5)] ?? OTHER_COLOR }} />
            <span className="grow">{r.name}</span>
            <span className="muted">{formatBytes(r.size)} · {formatPct(r.size / (total || sum))}</span>
          </button>
        ))}
      </div>
    </section>
  );
}

function NodeList({ nodes, selected, onPick, total }: { nodes: GraphNode[]; selected: string | null; onPick: (id: string) => void; total: number }) {
  const max = Math.max(1, ...nodes.map((n) => n.size));
  return (
    <div className="rows compact graph-rows">
      {nodes.map((n, i) => (
        <button key={n.id} className={"row clickable graph-row" + (selected === n.id ? " hot" : "")}
          onClick={() => onPick(n.id)} aria-current={selected === n.id ? "true" : undefined}
          style={{ animationDelay: `${Math.min(i, 14) * 18}ms` }}>
          <span className="row-icon"><NodeIcon n={n} color={colorOf(n, i)} /></span>
          <span className="row-name">
            <span className="primary">{n.name}</span>
            <span className="secondary">{secondary(n)}</span>
            <span className="row-bar"><span style={{ width: `${(n.size / max) * 100}%`, background: colorOf(n, i) }} /></span>
          </span>
          <span className="r num">{formatBytes(n.size)}</span>
          <span className="r muted num">{total ? formatPct(n.size / total) : ""}</span>
        </button>
      ))}
    </div>
  );
}

function secondary(n: GraphNode): string {
  if (n.kind === "owner") return n.installed ? "Installed app" : "Not in Installed apps";
  if (n.kind === "project") return n.path ? middleEllipsis(n.path, 48) : "Project";
  if (n.kind === "folder") return [n.owner, n.path && middleEllipsis(n.path, 44)].filter(Boolean).join(" · ");
  return KIND_LABEL[n.kind];
}

function NodeIcon({ n, color }: { n: GraphNode; color: string }) {
  if (n.kind === "folder") return <IconFolder style={{ color }} />;
  if (n.kind === "project") return <IconStack style={{ color }} />;
  return <span className="graph-dot" style={{ background: color }} />;
}

function NodeDetail({ id, trail, onOpen, onBack, total }: {
  id: string; trail: string[]; onOpen: (id: string) => void; onBack: (i: number) => void; total: number;
}) {
  const { go } = useApp();
  const { api, reveal } = useApp();
  const [d, setD] = useState<GraphDetail | null>(null);
  const [names, setNames] = useState<Record<string, string>>({});
  const [error, setError] = useState<string | null>(null);
  const [impact, setImpact] = useState<Impact | null>(null);

  useEffect(() => {
    let live = true;
    setError(null);
    setImpact(null);
    api.graphNode(id, 60).then((r) => {
      if (!live) return;
      setD(r);
      setNames((m) => ({ ...m, [r.id]: r.name }));
      if (r.kind === "folder" && r.path) api.impact(r.path).then((i) => live && setImpact(i)).catch(() => {});
    }).catch((e) => live && setError(e?.message ?? String(e)));
    return () => { live = false; };
  }, [api, id]);

  const groups = useMemo(() => {
    if (!d) return [];
    const out: { key: string; title: string; nodes: GraphNode[]; more: number }[] = [];
    const add = (list: GraphNode[], outgoing: boolean, count: number) => {
      const by = new Map<string, GraphNode[]>();
      for (const n of list) {
        // A folder's link to its parent is shown as the breadcrumb, not a list
        const k = (outgoing ? "out:" : "in:") + n.rel;
        if (!by.has(k)) by.set(k, []);
        by.get(k)!.push(n);
      }
      for (const [k, nodes] of by) {
        out.push({ key: k, title: relLabel(nodes[0].rel, outgoing), nodes, more: 0 });
      }
      const shown = list.length;
      if (count > shown && out.length) out[out.length - 1].more = count - shown;
    };
    add(d.out, true, d.out_count);
    add(d.in, false, d.in_count);
    return out;
  }, [d]);

  if (error) return <LoadError message={error} onRetry={() => onBack(trail.length - 1)} />;
  if (!d || d.id !== id) return <Loading />;

  return (
    <div className="graph-node" key={d.id}>
      {trail.length > 1 && (
        <nav className="graph-trail" aria-label="Where you came from">
          {trail.map((t, i) => (
            <span key={t + i}>
              {i > 0 && <IconArrowRight />}
              <button className="link" disabled={i === trail.length - 1} onClick={() => onBack(i)}>{names[t] ?? t.split(":").pop()}</button>
            </span>
          ))}
        </nav>
      )}
      <div className="card-head">
        <div style={{ minWidth: 0 }}>
          <div className="graph-kind">{KIND_LABEL[d.kind]}{d.kind === "owner" && (d.installed ? " · installed" : " · not in Installed apps")}</div>
          <h2 className="card-title graph-title">{d.name}</h2>
          <button className="link atlas-open-link" onClick={() => openAtlas(go, "graph", toFocus(d.id, d.path))}>View in the Atlas <IconArrowRight /></button>
          {d.path && <div className="card-sub selectable ellipsis" title={d.path}>{d.path}</div>}
        </div>
        <span className="group-size">{formatBytes(d.size)}</span>
      </div>

      <div className="graph-facts">
        <span>{formatCount(d.files)} {d.files === 1 ? "file" : "files"}</span>
        {total > 0 && <span>{formatPct(d.size / total)} of the scan</span>}
        {d.modified ? <span>changed {formatAgo(d.modified)}</span> : null}
        {d.risk && <RiskBadge risk={d.risk} />}
      </div>
      {d.reason && <p className="muted graph-reason">{d.reason}</p>}
      {d.kind === "folder" && <ImpactLine impact={impact ?? undefined} />}
      {d.kind === "folder" && d.path && (d.role === "unknown" || d.role === "leftover") && (
        <div style={{ marginTop: 10 }}><FolderGuessButton path={d.path} size={d.size} /></div>
      )}
      {d.path && <div style={{ marginTop: 10 }}><RevealButton onReveal={() => reveal(d.path!)} /></div>}

      {groups.length === 0 ? (
        <p className="muted" style={{ marginTop: 16 }}>Nothing else is connected to this.</p>
      ) : groups.map((g) => (
        <div key={g.key} className="graph-group">
          <div className="nav-label">{g.title}</div>
          {g.nodes.map((n, i) => (
            <button key={n.id} className="graph-link" onClick={() => onOpen(n.id)}
              style={{ animationDelay: `${Math.min(i, 10) * 22}ms` }}>
              <NodeIcon n={n} color={colorOf(n, i)} />
              <span className="grow ellipsis" title={n.path ?? n.name}>
                {n.name}
                {n.kind === "folder" && n.path && <span className="muted"> · {middleEllipsis(n.path, 40)}</span>}
              </span>
              <span className="muted num">{formatBytes(n.size)}</span>
              <IconArrowRight className="graph-go" />
            </button>
          ))}
          {g.more > 0 && <div className="muted graph-more">and {formatCount(g.more)} more</div>}
        </div>
      ))}
    </div>
  );
}
