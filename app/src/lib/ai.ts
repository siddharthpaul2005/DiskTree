// The built-in AI: hardware check and model choice, the Tauri commands that
// download and run llama.cpp, and the chat loop that answers from DiskTree's
// own read-only tools (the same ones the MCP connector offers).

import type { Api } from "./api";
import { formatBytes } from "./format";
import { isTauri } from "./platform";

// ── Hardware and choice ──

export interface Hardware {
  ram_total: number; ram_free: number; threads: number;
  avx2: boolean; avx512: boolean; arm64: boolean; on_battery: boolean;
  gpus: { name: string; vram: number; integrated: boolean }[];
  disk_free: number | null;
}

export interface CatalogItem {
  id: string; kind: "runtime" | "model"; name: string; file: string; url: string;
  size: number; sha256: string; license: string; tier: "" | Tier; blurb: string;
  installed: boolean;
}

export interface Download {
  id: string; name: string; done: number; total: number;
  state: "downloading" | "verifying" | "unpacking" | "done" | "failed" | "cancelled"; error: string;
}

export interface AiStatus {
  dir: string; items: CatalogItem[]; used: number;
  download: Download | null;
  running: { port: number; model: string; runtime: string } | null;
}

export type Tier = "small" | "standard" | "large";

export interface Recommendation {
  /** null: this PC shouldn't run a built-in model */
  tier: Tier | null;
  model: string | null;
  runtime: "runtime-cpu" | "runtime-vulkan";
  gpuLayers: number;
  threads: number;
  /** Memory on the graphics card the model runs on (0: processor only) */
  vram: number;
  reasons: string[];
}

const GB = 1024 ** 3;
const MODEL_FOR: Record<Tier, string> = { small: "qwen3-1.7b", standard: "qwen3-4b", large: "qwen3-8b" };
const TIER_ORDER: Tier[] = ["small", "standard", "large"];

/**
 * What this PC should run. Picks the biggest model that will feel quick, and
 * none at all where a model would make the PC struggle.
 */
export function recommend(hw: Hardware, catalog: Pick<CatalogItem, "id" | "size">[] = []): Recommendation {
  const reasons: string[] = [];
  const gpu = hw.gpus.find((g) => !g.integrated);
  const vram = gpu?.vram ?? 0;
  const ram = hw.ram_total;
  const threads = Math.max(2, Math.floor(hw.threads / 2));
  // A 4 GB card reports a little under 4 GB (3.87 GB on an RTX 3050 Laptop),
  // so the line is 2 GB: enough to hold all or part of a small model, and
  // even part of a model on the card is much faster than none.
  const useGpu = vram >= 2 * GB;
  const base = {
    runtime: (useGpu ? "runtime-vulkan" : "runtime-cpu") as Recommendation["runtime"],
    gpuLayers: useGpu ? 99 : 0,
    threads,
    vram: useGpu ? vram : 0,
  };

  if (hw.arm64) return { ...base, tier: null, model: null, reasons: ["This PC has an ARM processor, which the built-in AI doesn't support yet."] };
  if (!hw.avx2) return { ...base, tier: null, model: null, reasons: ["This processor lacks AVX2, which local models need to run at a usable speed."] };
  if (ram < 6 * GB) return { ...base, tier: null, model: null, reasons: [`${formatBytes(ram)} of memory is too little to run a model next to your other apps.`] };

  let tier: Tier = "small";
  if (ram >= 24 * GB && vram >= 8 * GB) tier = "large";
  else if (ram >= 12 * GB || vram >= 3.5 * GB) tier = "standard";

  reasons.push(`${formatBytes(ram)} of memory${gpu ? `, ${gpu.name} with ${formatBytes(vram)}` : ", no separate graphics card"}.`);
  if (useGpu) reasons.push(`The model runs on the ${gpu!.name} (DirectX/Vulkan, works with NVIDIA, AMD and Intel cards), which is several times faster than the processor.`);
  else reasons.push(`It runs on the processor, using ${threads} of ${hw.threads} threads so the PC stays responsive.`);

  // Step down while the model wouldn't fit on the disk with room to spare
  const sizeOf = (t: Tier) => catalog.find((c) => c.id === MODEL_FOR[t])?.size ?? 0;
  if (hw.disk_free != null) {
    while (sizeOf(tier) + 2 * GB > hw.disk_free && tier !== "small") tier = TIER_ORDER[TIER_ORDER.indexOf(tier) - 1];
    if (sizeOf(tier) + 2 * GB > hw.disk_free) {
      return { ...base, tier: null, model: null, reasons: [`Only ${formatBytes(hw.disk_free)} is free where models are saved. Free some space first.`] };
    }
  }
  if (hw.on_battery) reasons.push("You're on battery: answers drain it faster than usual.");
  return { ...base, tier, model: MODEL_FOR[tier], reasons };
}

// Transformer layers per model, to split one between the card and the processor
const LAYERS: Record<string, number> = { "qwen3-1.7b": 28, "qwen3-4b": 36, "qwen3-8b": 36 };
// Room the card needs besides the weights: the conversation memory (8K
// tokens, 8-bit) and llama.cpp's working buffers, measured on Qwen3-4B.
const GPU_OVERHEAD = 0.9 * GB;

/**
 * How many layers of `model` go on the graphics card: all of them (99) when
 * the whole model fits, otherwise as many as fit, the rest on the processor.
 */
export function gpuLayersFor(rec: Pick<Recommendation, "vram">, model: Pick<CatalogItem, "id" | "size">): number {
  if (!rec.vram) return 0;
  const room = rec.vram * 0.92 - GPU_OVERHEAD;
  if (room >= model.size) return 99;
  const layers = LAYERS[model.id] ?? 32;
  return Math.max(0, Math.floor(layers * (room / model.size)));
}

/** Whether a model is bigger than this PC's recommendation (still allowed, but slower). */
export function aboveTier(model: CatalogItem, rec: Recommendation): boolean {
  if (!rec.tier || !model.tier) return true;
  return TIER_ORDER.indexOf(model.tier as Tier) > TIER_ORDER.indexOf(rec.tier);
}

// ── Tauri commands ──

async function invoke<T>(cmd: string, args?: Record<string, unknown>): Promise<T> {
  const core = await import("@tauri-apps/api/core");
  try { return await core.invoke<T>(cmd, args); } catch (e) { throw new Error(String(e)); }
}

export const ai = {
  available: isTauri,
  status: () => invoke<AiStatus>("ai_status"),
  download: (id: string) => invoke<void>("ai_download", { id }),
  cancel: () => invoke<void>("ai_cancel_download"),
  remove: (id: string) => invoke<number>("ai_remove", { id }),
  start: (model: string, runtime: string, threads: number, gpuLayers: number) =>
    invoke<number>("ai_start", { model, runtime, threads, gpuLayers }),
  stop: () => invoke<void>("ai_stop"),
  touch: () => invoke<void>("ai_touch").catch(() => {}),
};

// ── Tool results for a small model ──

const BYTE_KEY = /(^|_)(size|bytes|total|free|wasted|used|allocated|vram|ram|safe_size|safe_total|net_delta|delta|bytes_per_day)$/;
const TIME_KEY = /(^|_)(modified|created_at|finished_at|full_at|scanned_at|ts)$/;

/**
 * Rewrites byte counts as "12.4 GB" and unix times as dates, so a small
 * model never has to convert numbers itself (where it often goes wrong).
 */
export function humanize(v: unknown, key = ""): unknown {
  if (Array.isArray(v)) return v.map((x) => humanize(x, key));
  if (v && typeof v === "object") {
    const out: Record<string, unknown> = {};
    for (const [k, x] of Object.entries(v as Record<string, unknown>)) out[k] = humanize(x, k);
    return out;
  }
  if (typeof v === "number" && key) {
    if (BYTE_KEY.test(key)) return (v < 0 ? "-" : "") + formatBytes(Math.abs(v));
    if (TIME_KEY.test(key) && v > 1e9) return new Date(v * 1000).toISOString().slice(0, 10);
    if (key === "days_left") return v > 3650 ? "more than 10 years" : `${Math.round(v)} days`;
  }
  return v;
}

const MAX_TOOL_CHARS = 5000;

function shorten(text: string): string {
  return text.length <= MAX_TOOL_CHARS ? text : text.slice(0, MAX_TOOL_CHARS) + "\n…(cut to fit; ask for something narrower to see more)";
}

// ── Chat ──

export interface ChatMessage {
  role: "system" | "user" | "assistant" | "tool";
  content: string;
  tool_calls?: { id: string; type: "function"; function: { name: string; arguments: string } }[];
  tool_call_id?: string;
}

export interface ToolStep { name: string; args: Record<string, unknown>; error?: string }

const TOOL_LABEL: Record<string, string> = {
  scan: "Scanned", scan_status: "Checked the scan", overview: "Looked at where the space goes",
  apps_and_projects: "Looked at apps and projects", find: "Searched", folder: "Looked inside a folder",
  what_breaks: "Checked what removing it breaks", cleanup_suggestions: "Looked at cleanup suggestions",
  largest_files: "Looked at the largest files", growth: "Looked at how the drives fill up", duplicates: "Looked for duplicates",
};

export function toolLabel(step: ToolStep): string {
  const what = (step.args.path ?? step.args.query ?? "") as string;
  return (TOOL_LABEL[step.name] ?? step.name) + (what ? `: ${what}` : "");
}

export const SYSTEM_PROMPT = [
  "You are DiskTree's assistant on the user's Windows PC. You answer questions about their disk space.",
  "Use the tools to look things up; never guess sizes, paths or what a folder is. If nothing is scanned yet, scan first (whole_pc for questions about the whole PC).",
  "You can't remove, move or change anything. When the user wants to free space, name the items, their sizes and what happens if each is removed (check what_breaks), then tell them to remove them in DiskTree's Clean up page, which asks them to confirm anything that breaks something.",
  "Never call something safe to remove if what_breaks says it breaks something.",
  "Answer in short plain sentences or a short list. Copy sizes exactly as the tools write them (for example \"762 MB\"); never convert units or add your own numbers. Don't mention tools or JSON.",
  "Look up only what you need, usually one or two tools, then answer. Only mention files and folders that a tool returned; never make up a path.",
].join(" ");

let rpcId = 1;
async function mcp(api: Api, method: string, params?: unknown): Promise<any> {
  const res = await api.mcp({ jsonrpc: "2.0", id: rpcId++, method, params });
  if (res.error) throw new Error(res.error.message);
  return res.result;
}

let toolCache: unknown[] | null = null;
async function openAiTools(api: Api) {
  if (!toolCache) {
    const r = await mcp(api, "tools/list");
    toolCache = r.tools.map((t: any) => ({
      type: "function",
      function: { name: t.name, description: t.description, parameters: t.inputSchema },
    }));
  }
  return toolCache!;
}

/**
 * A tool result as indented "key: value" lines. Small models copy JSON's
 * escaped backslashes into paths and stumble over braces; this reads like a note.
 */
export function plain(v: unknown, indent = ""): string {
  if (v === null || v === undefined) return "none";
  if (Array.isArray(v)) {
    if (v.length === 0) return "none";
    if (v.every((x) => typeof x !== "object" || x === null)) return v.map(String).join(", ");
    return nlJoin(v.map((x) => `${indent}- ${plain(x, indent + "  ").trimStart()}`));
  }
  if (typeof v === "object") {
    return nlJoin(Object.entries(v as Record<string, unknown>).map(([k, x]) =>
      typeof x === "object" && x !== null && !(Array.isArray(x) && x.every((y) => typeof y !== "object"))
        ? `${indent}${k}:\n${plain(x, indent + "  ")}`
        : `${indent}${k}: ${plain(x, indent)}`));
  }
  return String(v);
}
const nlJoin = (lines: string[]) => lines.join("\n");

async function callTool(api: Api, name: string, args: Record<string, unknown>): Promise<{ text: string; error?: string }> {
  try {
    const r = await mcp(api, "tools/call", { name, arguments: args });
    const raw: string = r.content?.[0]?.text ?? "";
    let text = raw;
    try { text = plain(humanize(JSON.parse(raw))); } catch { /* plain text */ }
    return r.isError ? { text, error: raw } : { text: shorten(text) };
  } catch (e: any) {
    return { text: `Error: ${e.message}`, error: e.message };
  }
}

interface StreamResult { content: string; toolCalls: NonNullable<ChatMessage["tool_calls"]> }

/** One streamed completion from llama-server. Calls onText with the text so far. */
async function complete(port: number, body: Record<string, unknown>, onText: (t: string) => void, signal?: AbortSignal): Promise<StreamResult> {
  const res = await fetch(`http://127.0.0.1:${port}/v1/chat/completions`, {
    method: "POST",
    headers: { "Content-Type": "application/json" },
    body: JSON.stringify({ ...body, stream: true }),
    signal,
  });
  if (!res.ok || !res.body) throw new Error(`The AI answered ${res.status}: ${await res.text().catch(() => "")}`);
  const reader = res.body.getReader();
  const dec = new TextDecoder();
  let buf = "", content = "";
  const calls: { id: string; name: string; args: string }[] = [];
  for (;;) {
    const { value, done } = await reader.read();
    if (done) break;
    buf += dec.decode(value, { stream: true });
    let nl: number;
    while ((nl = buf.indexOf("\n")) >= 0) {
      const line = buf.slice(0, nl).trim();
      buf = buf.slice(nl + 1);
      if (!line.startsWith("data:")) continue;
      const data = line.slice(5).trim();
      if (data === "[DONE]") continue;
      let j: any;
      try { j = JSON.parse(data); } catch { continue; }
      const d = j.choices?.[0]?.delta ?? {};
      if (d.content) { content += d.content; onText(content); }
      for (const tc of d.tool_calls ?? []) {
        const i = tc.index ?? 0;
        calls[i] ??= { id: tc.id ?? `call_${i}`, name: "", args: "" };
        if (tc.id) calls[i].id = tc.id;
        if (tc.function?.name) calls[i].name += tc.function.name;
        if (tc.function?.arguments) calls[i].args += tc.function.arguments;
      }
    }
  }
  return {
    content: stripThinking(content),
    toolCalls: calls.filter(Boolean).map((c) => ({ id: c.id, type: "function" as const, function: { name: c.name, arguments: c.args || "{}" } })),
  };
}

/** Qwen3 can still emit an empty <think></think> block: drop it. */
export function stripThinking(t: string): string {
  return t.replace(/<think>[\s\S]*?<\/think>\s*/g, "").replace(/^<think>[\s\S]*$/, "").trimStart();
}

/**
 * Answers the last user message, looking things up with DiskTree's tools as
 * needed. `history` is everything said so far (without the system prompt).
 */
export async function ask(opts: {
  api: Api; port: number; history: ChatMessage[];
  onText: (t: string) => void; onStep: (s: ToolStep) => void; signal?: AbortSignal;
}): Promise<ChatMessage[]> {
  const { api, port, onText, onStep, signal } = opts;
  const tools = await openAiTools(api);
  const messages: ChatMessage[] = [{ role: "system", content: SYSTEM_PROMPT }, ...opts.history];
  const added: ChatMessage[] = [];
  const seen = new Map<string, string>();
  const MAX_TOOL_ROUNDS = 3;
  for (let round = 0; round <= MAX_TOOL_ROUNDS; round++) {
    ai.touch();
    // Small models can keep looking things up; the last round has no tools, so it must answer
    const last = round === MAX_TOOL_ROUNDS;
    const r = await complete(port, {
      model: "local",
      messages: last ? [...messages, { role: "system", content: "Answer the user now, from what you looked up above." }] : messages,
      ...(last ? {} : { tools, tool_choice: "auto" }),
      temperature: 0.3, max_tokens: 900, chat_template_kwargs: { enable_thinking: false },
    }, (t) => onText(stripThinking(t)), signal);
    if (r.toolCalls.length === 0) {
      const msg: ChatMessage = { role: "assistant", content: r.content };
      added.push(msg);
      return added;
    }
    const call: ChatMessage = { role: "assistant", content: r.content, tool_calls: r.toolCalls };
    messages.push(call); added.push(call);
    for (const tc of r.toolCalls) {
      let args: Record<string, unknown> = {};
      try { args = JSON.parse(tc.function.arguments || "{}"); } catch { /* bad JSON from the model */ }
      const key = tc.function.name + JSON.stringify(args);
      const out = seen.has(key)
        ? { text: "You already looked this up; the result is above. Answer from it." }
        : await callTool(api, tc.function.name, args);
      if (!seen.has(key)) { seen.set(key, out.text); onStep({ name: tc.function.name, args, error: (out as { error?: string }).error }); }
      const msg: ChatMessage = { role: "tool", tool_call_id: tc.id, content: out.text };
      messages.push(msg); added.push(msg);
    }
    onText("");
  }
  const msg: ChatMessage = { role: "assistant", content: "I couldn't put an answer together. Try asking something narrower." };
  added.push(msg);
  return added;
}

// ── One-shot jobs ──

export interface FolderGuess {
  what: string;
  made_by: string;
  kind: "your files" | "app data" | "cache" | "game" | "development" | "backup" | "media library" | "system" | "unknown";
  can_be_rebuilt: boolean;
  confidence: "low" | "medium" | "high";
}

const GUESS_SCHEMA = {
  type: "object",
  properties: {
    made_by: { type: "string", description: "The app or tool that most likely made it, or 'unknown'" },
    what: { type: "string", description: "One plain sentence saying what this folder holds. Don't repeat the path." },
    kind: { type: "string", enum: ["your files", "app data", "cache", "game", "development", "backup", "media library", "system", "unknown"] },
    can_be_rebuilt: { type: "boolean", description: "True only if the app would download or rebuild it by itself" },
    confidence: { type: "string", enum: ["low", "medium", "high"] },
  },
  required: ["made_by", "what", "kind", "can_be_rebuilt", "confidence"],
};

/**
 * Asks the model what an unrecognised folder probably is, from its name,
 * path and the names inside it. A guess only: it never makes anything count
 * as safe to remove.
 */
export async function guessFolder(port: number, info: { path: string; size: string; children: { name: string; size: string; type: string }[] }, signal?: AbortSignal): Promise<FolderGuess> {
  ai.touch();
  const listing = info.children.slice(0, 25).map((c) => `${c.type === "dir" ? "[folder]" : "[file]"} ${c.name} (${c.size})`).join("\n");
  const res = await fetch(`http://127.0.0.1:${port}/v1/chat/completions`, {
    method: "POST",
    headers: { "Content-Type": "application/json" },
    signal,
    body: JSON.stringify({
      model: "local",
      temperature: 0.1,
      max_tokens: 300,
      chat_template_kwargs: { enable_thinking: false },
      response_format: { type: "json_schema", json_schema: { name: "folder_guess", schema: GUESS_SCHEMA } },
      messages: [
        {
          role: "system",
          content: [
            "You identify folders on Windows PCs from their path and contents. The parent folders usually name the app:",
            "AppData\\Roaming\\Code is Visual Studio Code, AppData\\Local\\Google\\Chrome is Google Chrome, AppData\\Local\\pip is Python's pip.",
            "Names like Cache, CachedData, Code Cache, GPUCache, Temp or logs mean a cache the app rebuilds by itself.",
            "Example: path C:\\Users\\me\\AppData\\Local\\Spotify\\Data, inside: many folders with short hex names →",
            '{"made_by":"Spotify","what":"Songs Spotify downloaded so they play faster or offline.","kind":"cache","can_be_rebuilt":true,"confidence":"high"}',
            "Say 'unknown' with low confidence when the names give no clue. Answer with JSON only.",
          ].join("\n"),
        },
        { role: "user", content: `Path: ${info.path}\nPath parts: ${info.path.split(/[\\/]/).filter(Boolean).join(" > ")}\nSize: ${info.size}\nInside:\n${listing || "(empty)"}` },
      ],
    }),
  });
  if (!res.ok) throw new Error(`The AI answered ${res.status}`);
  const j = await res.json();
  const text = stripThinking(j.choices?.[0]?.message?.content ?? "");
  return JSON.parse(text) as FolderGuess;
}

/** A few plain sentences on what grew, from a snapshot comparison. */
export async function summariseGrowth(port: number, diff: unknown, onText: (t: string) => void, signal?: AbortSignal): Promise<string> {
  ai.touch();
  const r = await complete(port, {
    model: "local", temperature: 0.3, max_tokens: 250, chat_template_kwargs: { enable_thinking: false },
    messages: [
      { role: "system", content: "You explain disk space changes on a Windows PC in 2 to 4 short plain sentences: what grew most, what it probably is, and whether it tends to clear by itself. Use the sizes exactly as given. No lists, no JSON." },
      { role: "user", content: JSON.stringify(humanize(diff)).slice(0, 6000) },
    ],
  }, (t) => onText(stripThinking(t)), signal);
  return r.content;
}
