// Shapes returned by the engine's local API (see src/service/engine.cpp)

export interface Drive {
  root: string;
  label: string;
  filesystem: string;
  type: "fixed" | "removable" | "network" | "cdrom" | "ramdisk" | "unknown" | string;
  total: number;
  free: number;
  used: number;
  ready: boolean;
}

export type ScanState = "idle" | "scanning" | "building" | "done" | "cancelled" | "error";

export interface ScanResultInfo {
  scan_path: string;
  total_size: number;
  total_files: number;
  total_dirs: number;
  elapsed: number;
  method?: "walk" | "mft"; // "mft": read from the NTFS file table (instant scan)
  skipped: number;
  finished_at: number;
  /** Bytes the files really take on disk (hard links once, compression, cluster rounding) */
  allocated: number;
  /** Space on the drive(s) the scan is on; null when unknown */
  volume: Volume | null;
}

export interface Volume {
  total: number;
  free: number;
  used: number;
  drives: string[];
  /** Size of the drives' NTFS file table; only known with administrator rights */
  file_table?: number | null;
  /** true when the scan covered the whole drive(s), so used - allocated is hidden space */
  complete: boolean;
}

export interface ScanStatus {
  state: ScanState;
  running: boolean;
  scan_path: string;
  error: string;
  files: number;
  dirs: number;
  bytes: number;
  current_path: string;
  elapsed: number;
  result: ScanResultInfo | null;
}

export interface FileItem {
  type: "file";
  name: string;
  path: string;
  size: number;
  ext: string;
  modified: number;
  pct: number;
}

export interface DirItem {
  type: "dir";
  name: string;
  path: string;
  size: number;
  files: number;
  dirs: number;
  modified: number;
  pct: number;
  denied: boolean;
  has_children?: boolean;
  children?: TreeItem[];
}

export interface OtherItem {
  type: "other";
  name: string;
  path: string;
  size: number;
  count: number;
  pct: number;
}

export type TreeItem = FileItem | DirItem | OtherItem;

export interface NodeResponse extends DirItem {
  breadcrumb: { name: string; path: string }[];
}

export interface ExtensionStat {
  ext: string;
  size: number;
  count: number;
}

export interface SearchResponse {
  query: string;
  dirs: DirItem[];
  files: FileItem[];
}

export interface Snapshot {
  id: number;
  scan_path: string;
  label: string;
  created_at: number;
  total_size: number;
  total_files: number;
  total_dirs: number;
  matches_current?: boolean;
}

export interface Delta {
  path: string;
  before: number;
  after: number;
  delta: number;
}

export interface DiffResponse {
  snapshot: Snapshot;
  scan_path: string;
  same_path: boolean;
  net_delta: number;
  unchanged: number;
  counts: { added: number; removed: number; grown: number; shrunk: number };
  bytes: { added: number; removed: number; grown: number; shrunk: number };
  dirs: Delta[];
  added: Delta[];
  removed: Delta[];
  grown: Delta[];
  shrunk: Delta[];
}

export interface Place {
  id: string;
  name: string;
  path: string;
}

/** Name the engine gives the root of a whole-PC scan. */
export const WHOLE_PC = "This PC";

export interface Health {
  name: string;
  version: string;
  db: string;
  /** Running as administrator */
  elevated?: boolean;
  /** Can read every folder, including ones closed to administrators */
  full_read?: boolean;
}

// ── Storage intelligence (Phase 2) ───────────────────────────────

export type RoleId = "user" | "app" | "regenerable" | "cache" | "leftover" | "system" | "trash" | "unknown";
export type Risk = "safe" | "review" | "careful";
export type Fix = "none" | "recycle" | "settings" | "empty-bin" | "uninstall" | "info";

export interface CategoryStat { id: string; label: string; size: number; files: number }
export interface RoleStat { id: RoleId; label: string; size: number; files: number }
export interface CategoriesResponse { categories: CategoryStat[]; roles: RoleStat[]; apps_known: number }

export interface Classification {
  path: string;
  type: "dir" | "file";
  role: RoleId;
  role_label: string;
  category: string | null;
  risk: Risk;
  fix: Fix;
  confidence: number;
  rule: string;
  owner: string;
  reason: string;
  own_label?: boolean;
  from?: string;
}

/** What happens if an item is removed (engine: intel/impact.hpp) */
export type Severity = "none" | "slow" | "breaks";
export interface Impact {
  severity: Severity;
  headline: string;
  details: string[];
  commands: string[];
  recover: string;
}

export interface Suggestion {
  id: string;
  group: string;
  path: string;
  name: string;
  is_dir: boolean;
  size: number;
  files: number;
  modified: number;
  risk: Risk;
  fix: Fix;
  confidence: number;
  rule: string;
  owner: string;
  reason: string;
  keep_folder: boolean;
  impact: Impact;
}

export interface AdviceGroup { id: string; title: string; blurb: string; size: number; safe_size: number; count: number }

export interface Advice {
  groups: AdviceGroup[];
  items: Suggestion[];
  total: number;
  safe_total: number;
  /** Something was removed since the scan: sizes elsewhere are out of date */
  stale: boolean;
  elevated: boolean;
}

export interface DuplicateGroup {
  size: number;
  hash: string;
  wasted: number;
  /** Removing a copy in this group would break something */
  breaks?: boolean;
  files: { path: string; name: string; modified: number; impact?: Impact }[];
}

export interface DuplicatesResponse {
  state: "idle" | "running" | "done" | "cancelled";
  bytes_done: number;
  bytes_total: number;
  groups: DuplicateGroup[];
  count: number;
  wasted: number;
}

export interface RecycleItem { path: string; keep_folder?: boolean; acknowledged?: boolean; duplicate_of?: string }

export interface RecyclePlan {
  dry_run: boolean;
  items: { path: string; keep_folder: boolean; size: number; ok: boolean; problem: string;
           impact?: Impact; needs_ack?: boolean }[];
  bytes: number;
  count: number;
  blocked: number;
  /** Items that break something and weren't confirmed */
  unconfirmed?: number;
  started?: boolean;
}

export interface MovePlan {
  dry_run: boolean;
  src: string;
  dest: string;
  bytes: number;
  files: number;
  dest_free: number;
  problems: string[];
  ok: boolean;
  started?: boolean;
}

export interface ActionJob {
  kind: string;
  state: "idle" | "running" | "done" | "failed";
  bytes_done: number;
  bytes_total: number;
  result: any;
}

export interface ActionRecord {
  id: number;
  kind: "recycle" | "move" | "empty-bin";
  created_at: number;
  state: "done" | "partial" | "undone" | "failed";
  bytes: number;
  title: string;
  undoable: boolean;
  src?: string;
  dest?: string;
  /** impact: what removing it was expected to do, as shown before it was removed. */
  items?: { path: string; bytes: number; skipped: number; error: string; impact?: Impact }[];
  undo_errors?: { path: string; error: string }[];
}

export interface Forecast {
  enough_data: boolean;
  bytes_per_day: number;
  days_left: number;
  full_at: number;
  fit: number;
  samples: number;
  span_days: number;
}

export type AlertLevel = "none" | "warning" | "critical";

export interface DriveHistory {
  root: string;
  label: string;
  total: number;
  free: number;
  /** [unix seconds, used bytes] */
  points: [number, number][];
  forecast: Forecast;
  alert: { level: AlertLevel; message: string };
}

export interface HistoryResponse {
  drives: DriveHistory[];
  snapshots: { id: number; created_at: number; total_size: number; label: string }[];
  baseline: number | null;
}

export interface DriveAlert { drive: string; level: AlertLevel; message: string; free: number; total: number }

export interface Settings { auto_snapshot: boolean; alerts: boolean }

// ── Knowledge graph ──
export type NodeKind = "owner" | "project" | "folder" | "role" | "category";
export interface GraphNode {
  id: string; kind: NodeKind; name: string; size: number; files: number;
  path?: string; modified?: number; installed?: boolean;
  role?: RoleId; risk?: Risk; category?: string; rule?: string; owner?: string; reason?: string;
  /** On a neighbour: how it is connected (owns, builds, inside, has_role, in_category). */
  rel?: string;
}
export interface GraphOverview {
  scan_path: string; total_size: number;
  counts: { nodes: number; edges: number; owners: number; projects: number; folders: number };
  roles: GraphNode[]; categories: GraphNode[];
  owners: GraphNode[]; projects: GraphNode[]; folders: GraphNode[];
  stale: boolean;
}
export interface GraphDetail extends GraphNode { out: GraphNode[]; out_count: number; in: GraphNode[]; in_count: number }
export interface GraphSearch { query: string; count: number; nodes: GraphNode[] }

export interface NvmeHealth {
  temperature_c: number;
  life_used_pct: number;
  spare_pct: number;
  spare_threshold: number;
  bytes_read: number;
  bytes_written: number;
  power_on_hours: number;
  power_cycles: number;
  unsafe_shutdowns: number;
  media_errors: number;
  critical_warning: boolean;
}

export interface DiskHealth {
  number: number;
  model: string;
  bus: string;
  media: string;
  size: number;
  status: "healthy" | "warning" | "unhealthy" | "unknown";
  drives: string[];
  verdict: "good" | "watch" | "replace" | "unknown";
  notes: string[];
  nvme: NvmeHealth | null;
}

export interface FolderSize {
  path: string;
  size: number;
  allocated: number;
  files: number;
  folders: number;
  skipped: number;
  seconds: number;
}
