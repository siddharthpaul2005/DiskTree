// Colour system for the charts: clear, friendly hues on dark glass.
// Red is left out of the ranking: it only means danger.

export const PALETTE = [
  "#4f92ff", // blue
  "#ff8f47", // orange
  "#2fc4b0", // teal
  "#f2b824", // yellow
  "#ec6a8c", // rose
  "#62bdf0", // sky
  "#79c962", // green
  "#c08e62", // tan
  "#8a9bb0", // slate
  "#f3a78f", // peach
] as const;

export const OTHER_COLOR = "#5f6b7b";
export const FILE_TINT = "#8a9bb0";

/** Stable colour for the i-th ranked item. */
export function rankColor(i: number): string {
  return PALETTE[i % PALETTE.length];
}

/** Same hue, darker for deeper rings. depth 0 = the hue itself. */
export function shade(hex: string, depth: number): string {
  const { r, g, b } = hexToRgb(hex);
  const t = Math.min(0.66, depth * 0.27);
  const mix = (c: number) => Math.round(c + (30 - c) * t); // recedes the deeper it goes
  return rgbToHex(mix(r), mix(g), mix(b));
}

export function withAlpha(hex: string, alpha: number): string {
  const { r, g, b } = hexToRgb(hex);
  return `rgba(${r}, ${g}, ${b}, ${alpha})`;
}

export function hexToRgb(hex: string) {
  const h = hex.replace("#", "");
  const full = h.length === 3 ? h.split("").map((c) => c + c).join("") : h;
  const n = parseInt(full, 16);
  return { r: (n >> 16) & 255, g: (n >> 8) & 255, b: n & 255 };
}

function rgbToHex(r: number, g: number, b: number) {
  return "#" + [r, g, b].map((v) => v.toString(16).padStart(2, "0")).join("");
}

// ── File categories ──────────────────────────────────────────────

export interface Category {
  id: string;
  label: string;
  color: string;
}

export const CATEGORIES: Category[] = [
  { id: "video", label: "Videos", color: "#ec6a8c" },
  { id: "image", label: "Photos", color: "#ff8f47" },
  { id: "audio", label: "Music & audio", color: "#79c962" },
  { id: "doc", label: "Documents", color: "#4f92ff" },
  { id: "archive", label: "Archives & disk images", color: "#c08e62" },
  { id: "code", label: "Code & data", color: "#62bdf0" },
  { id: "app", label: "Apps", color: "#2fc4b0" },
  { id: "game", label: "Games", color: "#f2b824" },
  { id: "system", label: "System", color: "#8a9bb0" },
  { id: "other", label: "Other", color: OTHER_COLOR },
];

export function categoryById(id: string): Category {
  return CATEGORIES.find((c) => c.id === id) ?? CATEGORIES[CATEGORIES.length - 1];
}

/** What part a folder plays, from the engine's classifier. */
export const ROLE_COLORS: Record<string, string> = {
  user: "#4f92ff",
  app: "#2fc4b0",
  regenerable: "#79c962",
  cache: "#ff8f47",
  leftover: "#f2b824",
  system: "#8a9bb0",
  trash: "#f2555f",
  unknown: OTHER_COLOR,
};

const EXT_TO_CAT: Record<string, string> = {};
const add = (cat: string, exts: string) => exts.split(" ").forEach((e) => (EXT_TO_CAT[e] = cat));
add("video", "mp4 mkv avi mov wmv webm m4v flv mpg mpeg ts m2ts 3gp");
add("image", "jpg jpeg png gif bmp webp heic heif tif tiff raw cr2 nef arw dng svg ico psd");
add("audio", "mp3 flac wav aac ogg m4a wma opus aiff");
add("doc", "pdf doc docx xls xlsx ppt pptx odt ods odp txt rtf md csv epub");
add("archive", "zip rar 7z tar gz bz2 xz zst iso img vhd vhdx vmdk wim esd cab");
add("code", "js ts tsx jsx py java c cpp h hpp cs go rs rb php json xml yml yaml sql db sqlite log html css");
add("app", "exe dll msi sys lib a so pdb obj msix appx node");
add("game", "pak vpk bsa ba2 upk uasset forge bundle assets ucas utoc");

export function categoryOf(ext: string): Category {
  const id = EXT_TO_CAT[ext.replace(/^\./, "").toLowerCase()] ?? "other";
  return CATEGORIES.find((c) => c.id === id)!;
}

/** Readable text colour (dark or light) for a label drawn on `hex`. */
export function textOn(hex: string): string {
  const { r, g, b } = hexToRgb(hex);
  const lin = (c: number) => { const s = c / 255; return s <= 0.03928 ? s / 12.92 : ((s + 0.055) / 1.055) ** 2.4; };
  const L = 0.2126 * lin(r) + 0.7152 * lin(g) + 0.0722 * lin(b);
  return L > 0.18 ? "#0c0b09" : "#f5f5f4";
}
