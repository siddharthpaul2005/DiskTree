import type {
  ActionJob, ActionRecord, Advice, CategoriesResponse, Classification, DiffResponse, Drive,
  DriveAlert, DuplicatesResponse, ExtensionStat, FileItem, DirItem, Health, HistoryResponse,
  MovePlan, NodeResponse, Place, RecycleItem, RecyclePlan, ScanStatus, SearchResponse, Settings, Snapshot, GraphDetail, GraphOverview, GraphSearch, Impact, DiskHealth, FolderSize } from "./types";

export class ApiError extends Error {
  constructor(public status: number, public code: string, message: string) {
    super(message);
  }
}

type Params = Record<string, string | number | boolean | undefined>;

/** Thin client for the engine's local HTTP API. */
export class Api {
  constructor(public readonly base: string, private readonly token: string) {}

  private async request<T>(method: string, path: string, params?: Params, body?: unknown): Promise<T> {
    const url = new URL(this.base + path);
    for (const [k, v] of Object.entries(params ?? {}))
      if (v !== undefined) url.searchParams.set(k, String(v));
    let res: Response;
    try {
      res = await fetch(url, {
        method,
        headers: {
          "X-DiskTree-Token": this.token,
          ...(body !== undefined ? { "Content-Type": "application/json" } : {}),
        },
        body: body !== undefined ? JSON.stringify(body) : undefined,
      });
    } catch {
      throw new ApiError(0, "offline", "The DiskTree engine is not responding");
    }
    const text = await res.text();
    let data: any = null;
    try { data = text ? JSON.parse(text) : null; } catch { /* not JSON */ }
    if (!res.ok)
      throw new ApiError(res.status, data?.error ?? "http", data?.message ?? `Request failed (${res.status})`);
    return data as T;
  }

  health() { return this.request<Health>("GET", "/api/health"); }
  drives() { return this.request<Drive[]>("GET", "/api/drives"); }
  places() { return this.request<Place[]>("GET", "/api/places"); }

  /**
   * Scans a folder, or every fixed drive when `opts.wholePc` is set.
   * `fullRead`: the engine can read every folder (administrator), so
   * System Volume Information (restore points) is scanned too.
   */
  startScan(path: string, opts: { skipDevFolders?: boolean; wholePc?: boolean; fullRead?: boolean } = {}) {
    return this.request<ScanStatus>("POST", "/api/scan", undefined, {
      path,
      whole_pc: !!opts.wholePc,
      default_excludes: false,
      excludes: [
        // Unreadable without administrator rights. The Recycle Bin is always
        // scanned: it is space you can free.
        ...(opts.fullRead ? [] : ["System Volume Information"]),
        ...(opts.skipDevFolders ? ["node_modules", ".git"] : []),
      ],
    });
  }
  cancelScan() { return this.request<ScanStatus>("POST", "/api/scan/cancel"); }
  status() { return this.request<ScanStatus>("GET", "/api/scan/status"); }

  node(path: string, depth = 1, maxChildren = 200, minFraction = 0) {
    return this.request<NodeResponse>("GET", "/api/node", {
      path, depth, max_children: maxChildren, min_fraction: minFraction,
    });
  }
  topFiles(n = 50) { return this.request<FileItem[]>("GET", "/api/top-files", { n }); }
  topDirs(n = 50) { return this.request<DirItem[]>("GET", "/api/top-dirs", { n }); }
  extensions(n = 50) { return this.request<ExtensionStat[]>("GET", "/api/extensions", { n }); }
  search(q: string, limit = 100) { return this.request<SearchResponse>("GET", "/api/search", { q, limit }); }

  snapshots() { return this.request<Snapshot[]>("GET", "/api/snapshots"); }
  saveSnapshot(label: string) { return this.request<Snapshot>("POST", "/api/snapshots", undefined, { label }); }
  deleteSnapshot(id: number) { return this.request<{ deleted: boolean }>("DELETE", `/api/snapshots/${id}`); }
  diff(id: number, limit = 200) { return this.request<DiffResponse>("GET", "/api/diff", { snapshot: id, limit }); }

  reveal(path: string) { return this.request<{ opened: boolean }>("POST", "/api/reveal", undefined, { path }); }

  // ── Storage intelligence ──
  categories() { return this.request<CategoriesResponse>("GET", "/api/categories"); }
  classify(path: string) { return this.request<Classification>("GET", "/api/classify", { path }); }
  advice() { return this.request<Advice>("GET", "/api/advice"); }
  /** What removing a path would break, and how to get it back. */
  impact(path: string, duplicateOf = "") {
    return this.request<Impact>("GET", "/api/impact", duplicateOf ? { path, duplicate_of: duplicateOf } : { path });
  }

  // ── Knowledge graph ──
  graph() { return this.request<GraphOverview>("GET", "/api/graph"); }
  graphSearch(q: string, kind = "", limit = 40) {
    return this.request<GraphSearch>("GET", "/api/graph/search", { q, kind, limit });
  }
  // ── Disk health and widgets ──
  /** Every physical disk's health (needs no scan). */
  diskHealth() { return this.request<{ disks: DiskHealth[] }>("GET", "/api/health/disks").then((r) => r.disks); }
  /** One folder's size, measured on its own without touching the current scan. */
  folderSize(path: string) { return this.request<FolderSize>("GET", "/api/size", { path }); }

  // ── Built-in AI ──
  /** What this PC can run; `dir` is where models would be saved, for its free space. */
  aiHardware(dir = "") { return this.request<import("./ai").Hardware>("GET", "/api/ai/hardware", dir ? { dir } : undefined); }
  /** One JSON-RPC message to DiskTree's read-only tools (the same ones the MCP connector offers). */
  mcp(message: unknown) { return this.request<any>("POST", "/api/mcp", undefined, message); }

  graphNode(id: string, limit = 60) { return this.request<GraphDetail>("GET", "/api/graph/node", { id, limit }); }

  findDuplicates(minSize = 1024 * 1024) {
    return this.request<DuplicatesResponse>("POST", "/api/duplicates", undefined, { min_size: minSize });
  }
  cancelDuplicates() { return this.request<DuplicatesResponse>("POST", "/api/duplicates/cancel"); }
  duplicates(limit = 300) { return this.request<DuplicatesResponse>("GET", "/api/duplicates", { limit }); }

  /** dryRun: only check what would happen */
  /** acknowledged: the user confirmed what breaks. duplicate_of: the copy that stays. */
  recycle(items: RecycleItem[], dryRun: boolean, title = "") {
    return this.request<RecyclePlan>("POST", "/api/actions/recycle", undefined, { items, dry_run: dryRun, title });
  }
  emptyBin(drive: string, dryRun: boolean) {
    return this.request<{ drive: string; bytes: number; started?: boolean }>(
      "POST", "/api/actions/empty-bin", undefined, { drive, dry_run: dryRun });
  }
  moveFolder(src: string, dest: string, dryRun: boolean) {
    return this.request<MovePlan>("POST", "/api/actions/move", undefined, { src, dest, dry_run: dryRun });
  }
  undo(id: number) { return this.request<{ started: boolean }>("POST", `/api/actions/${id}/undo`); }
  job() { return this.request<ActionJob>("GET", "/api/actions/job"); }
  actions(limit = 100) { return this.request<ActionRecord[]>("GET", "/api/actions", { limit }); }

  history(path: string) { return this.request<HistoryResponse>("GET", "/api/history", { path }); }
  alerts() { return this.request<DriveAlert[]>("GET", "/api/alerts"); }
  settings() { return this.request<Settings>("GET", "/api/settings"); }
  saveSettings(s: Partial<Settings>) { return this.request<Settings>("POST", "/api/settings", undefined, s); }
  openSettings(page: "storage" | "temp-files" | "apps" | "restore" | "virtual-memory") {
    return this.request<{ opened: boolean }>("POST", "/api/open-settings", undefined, { page });
  }

  /** Polls the running action until it finishes; reports progress as it goes. */
  async waitForJob(onProgress?: (j: ActionJob) => void): Promise<ActionJob> {
    for (;;) {
      const j = await this.job();
      onProgress?.(j);
      if (j.state !== "running") return j;
      await new Promise((r) => setTimeout(r, 250));
    }
  }
}
