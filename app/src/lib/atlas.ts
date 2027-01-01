// Atlas: what to show around a focused item, and where to put it.
// Pure functions, so the layout is tested without a browser.

import type { GraphDetail, GraphNode, NodeKind, NodeResponse, TreeItem } from "./types";

/** What the Atlas is centred on: a folder (or file) by path, or a graph item by id. */
export type Focus = { kind: "folder"; path: string } | { kind: "graph"; id: string };

export type AKind = "folder" | "file" | "other" | NodeKind;

export interface ANode {
  key: string;
  focus: Focus | null;      // null: not something you can move to (a file, "smaller items")
  name: string;
  size: number;
  kind: AKind;
  path?: string;
  modified?: number;
  role?: string;
  note?: string;
}

export interface AGroup {
  id: "up" | "inside" | "keeps" | "partof" | "what" | "folders" | "clean" | "files" | "grew";
  title: string;
  /** These add up into what's in focus, as contents do */
  inward: boolean;
  nodes: ANode[];
  /** Items left out because there are too many */
  hidden: number;
  hiddenSize: number;
}

export interface AData {
  center: ANode;
  groups: AGroup[];
  /** Which drive or scan this is a share of */
  total: number;
}

/** The fan scrolls, so a group can hold many more than fit on screen */
export const MAX_PER_GROUP = 80;

/** The engine's id for a folder in the knowledge graph. */
export function folderId(path: string): string {
  let p = path.replace(/\//g, "\\").toLowerCase();
  while (p.length > 1 && p.endsWith("\\") && p[p.length - 2] !== ":") p = p.slice(0, -1);
  return "folder:" + p;
}

export function focusKey(f: Focus): string {
  return f.kind === "folder" ? folderId(f.path) : f.id;
}

const GRAPH_KIND: Record<string, AKind> = { owner: "owner", project: "project", folder: "folder", role: "role", category: "category" };

function fromGraph(n: GraphNode): ANode {
  const isFolder = n.kind === "folder" && !!n.path;
  return {
    key: isFolder ? folderId(n.path!) : n.id,
    focus: isFolder ? { kind: "folder", path: n.path! } : { kind: "graph", id: n.id },
    name: n.name, size: n.size, kind: GRAPH_KIND[n.kind] ?? "folder",
    path: n.path, modified: n.modified, role: n.kind === "role" ? n.id.slice(5) : n.role,
  };
}

function fromTree(t: TreeItem): ANode {
  if (t.type === "dir") {
    return { key: folderId(t.path), focus: { kind: "folder", path: t.path }, name: t.name, size: t.size, kind: "folder", path: t.path, modified: t.modified };
  }
  if (t.type === "file") {
    return { key: "file:" + t.path.toLowerCase(), focus: null, name: t.name, size: t.size, kind: "file", path: t.path, modified: t.modified };
  }
  return { key: "other:" + t.path.toLowerCase(), focus: null, name: t.name, size: t.size, kind: "other", note: `${t.count} small items` };
}

function group(id: AGroup["id"], title: string, inward: boolean, all: ANode[], max = MAX_PER_GROUP): AGroup | null {
  if (!all.length) return null;
  const sorted = [...all].sort((a, b) => b.size - a.size);
  const nodes = sorted.slice(0, max);
  const rest = sorted.slice(max);
  return { id, title, inward, nodes, hidden: rest.length, hiddenSize: rest.reduce((s, n) => s + n.size, 0) };
}

/** Builds the view around a folder from its contents and its knowledge-graph links. */
export function folderData(node: NodeResponse, graph: GraphDetail | null, total: number): AData {
  const center: ANode = {
    key: folderId(node.path), focus: { kind: "folder", path: node.path }, name: node.name || node.path,
    size: node.size, kind: "folder", path: node.path, modified: node.modified,
    role: graph?.role,
  };
  const groups: (AGroup | null)[] = [];
  const crumbs = node.breadcrumb ?? [];
  if (crumbs.length > 1) {
    const up = crumbs[crumbs.length - 2];
    groups.push({ id: "up", title: "Up", inward: false, hidden: 0, hiddenSize: 0,
      nodes: [{ key: folderId(up.path), focus: { kind: "folder", path: up.path }, name: up.name || up.path, size: 0, kind: "folder", path: up.path }] });
  }
  const kids = (node.children ?? []).filter((c) => c.size > 0);
  groups.push(group("inside", "Inside", true, kids.map(fromTree)));
  if (graph) {
    const keptBy = graph.in.filter((n) => n.kind === "owner" || n.kind === "project").map(fromGraph);
    // "Not classified" says nothing, so it isn't drawn
    const what = graph.out.filter((n) => (n.rel === "has_role" || n.rel === "in_category") && n.id !== "role:unknown").map(fromGraph);
    groups.push(group("partof", "Kept by", false, keptBy, 6));
    groups.push(group("what", "What it is", false, what, 4));
  }
  return { center, groups: groups.filter((g): g is AGroup => !!g), total };
}

/** Builds the view around an app, project, role or file type. */
export function graphData(d: GraphDetail, total: number): AData {
  const center: ANode = {
    key: d.id, focus: { kind: "graph", id: d.id }, name: d.name, size: d.size, kind: GRAPH_KIND[d.kind] ?? "folder",
    path: d.path, role: d.kind === "role" ? d.id.slice(5) : d.role,
  };
  const keeps = d.out.filter((n) => n.rel === "owns" || n.rel === "builds").map(fromGraph);
  const inside = d.out.filter((n) => n.rel === "inside").map(fromGraph);
  const members = d.in.filter((n) => n.rel === "has_role" || n.rel === "in_category").map(fromGraph);
  const partof = d.in.filter((n) => n.rel !== "has_role" && n.rel !== "in_category").map(fromGraph);
  const keepsTitle = d.kind === "project" ? "Build output it makes" : "Folders it keeps";
  const groups = [
    group("keeps", keepsTitle, true, keeps),
    group("folders", "Folders", true, [...members, ...inside]),
    group("partof", "Part of", false, partof, 6),
  ].filter((g): g is AGroup => !!g);
  // Hidden counts include links the engine didn't send (it sends the biggest)
  const sent = d.out.length + d.in.length;
  const total_links = d.out_count + d.in_count;
  if (total_links > sent && groups.length) {
    const g = groups[0];
    g.hidden += total_links - sent;
  }
  return { center, groups, total };
}

/** Groups worth a card: everything but the parent, which has its own button. */
export function cards(data: AData, extra: AGroup[] = []): AGroup[] {
  const own = data.groups.filter((g) => g.id !== "up");
  return [...own.filter((g) => g.inward), ...extra.filter((g) => g.nodes.length), ...own.filter((g) => !g.inward)];
}

/** A group of paths that sit inside a folder, biggest first. */
export function within(id: AGroup["id"], title: string, folder: string, all: ANode[]): AGroup {
  const base = folder.toLowerCase().replace(/\\$/, "") + "\\";
  const nodes = all.filter((n) => n.path && n.path.toLowerCase().startsWith(base)).sort((x, y) => y.size - x.size);
  return { id, title, inward: true, nodes: nodes.slice(0, MAX_PER_GROUP), hidden: Math.max(0, nodes.length - MAX_PER_GROUP),
    hiddenSize: nodes.slice(MAX_PER_GROUP).reduce((t, n) => t + n.size, 0) };
}

export interface Slot { index: number; x: number; y: number; fade: number }

export interface Fan {
  orb: { x: number; y: number; r: number };
  card: { x: number; w: number; h: number; gap: number };
  slots: Slot[];
  /** How many items fit, and how far the fan can scroll */
  rows: number;
  maxScroll: number;
}

const ROW = 36;

/**
 * Places the orb, the column of category cards and the fan of items. Items
 * sit on an arc that bulges to the right; `scroll` is the index of the first
 * one shown. The ends fade when there's more to scroll to.
 */
export function fan(count: number, scroll: number, w: number, h: number): Fan {
  const cy = h / 2;
  const wide = w >= 860;
  const orb = { x: wide ? Math.max(118, w * 0.13) : 92, y: cy, r: wide ? 62 : 50 };
  const card = { x: orb.x + orb.r + (wide ? 74 : 46), w: 146, h: 52, gap: 14 };
  const rows = Math.max(3, Math.floor((h - 72) / ROW));
  const shown = Math.min(count, rows);
  const maxScroll = Math.max(0, count - rows);
  const from = Math.min(maxScroll, Math.max(0, scroll));
  const right = card.x + card.w;
  // Labels need about 190 px to the right of the arc
  const reach = Math.max(70, w - right - 196);
  const bulge = Math.min(130, reach * 0.42);
  const span = Math.max(1, (rows - 1) / 2);
  const slots: Slot[] = [];
  for (let i = 0; i < shown; i++) {
    const pos = i - (shown - 1) / 2;
    const t = pos / span;                       // -1 at the top row, 1 at the bottom
    const index = from + i;
    const more = (i === 0 && from > 0) || (i === shown - 1 && from < maxScroll);
    const next = (i === 1 && from > 0) || (i === shown - 2 && from < maxScroll);
    slots.push({ index, x: right + reach - bulge + bulge * Math.cos((t * Math.PI) / 2.3), y: cy + pos * ROW, fade: more ? 0.25 : next ? 0.6 : 1 });
  }
  return { orb, card, slots, rows, maxScroll };
}

/** A line that leaves flat, sweeps, and arrives flat. */
export function sweep(x0: number, y0: number, x1: number, y1: number): string {
  const d = x1 - x0;
  const f = (n: number) => n.toFixed(1);
  return `M ${f(x0)} ${f(y0)} C ${f(x0 + d * 0.5)} ${f(y0)} ${f(x1 - d * 0.55)} ${f(y1)} ${f(x1)} ${f(y1)}`;
}

/** File changes since a snapshot, as absolute lower-case paths. */
export interface Growth { since: number; files: { path: string; delta: number }[] }

/** How much a folder changed: the sum of the changed files inside it. */
export function growthOf(g: Growth, path: string): number {
  const p = path.toLowerCase().replace(/\\$/, "") + "\\";
  let sum = 0;
  for (const f of g.files) if (f.path.startsWith(p)) sum += f.delta;
  return sum;
}
