import { describe, expect, it } from "vitest";
import { aboveTier, gpuLayersFor, humanize, plain, recommend, stripThinking, type Hardware } from "./ai";

const GB = 1024 ** 3;
const hw = (o: Partial<Hardware>): Hardware => ({
  ram_total: 16 * GB, ram_free: 8 * GB, threads: 8, avx2: true, avx512: false, arm64: false,
  on_battery: false, gpus: [], disk_free: 100 * GB, ...o,
});
const catalog = [
  { id: "qwen3-1.7b", size: 1.3 * GB }, { id: "qwen3-4b", size: 2.5 * GB }, { id: "qwen3-8b", size: 5 * GB },
];

describe("recommend", () => {
  it("offers nothing without AVX2, on ARM, or with too little memory", () => {
    expect(recommend(hw({ avx2: false })).model).toBeNull();
    expect(recommend(hw({ arm64: true })).model).toBeNull();
    expect(recommend(hw({ ram_total: 4 * GB })).model).toBeNull();
  });
  it("picks the small model on an 8 GB laptop, on the processor with half the threads", () => {
    const r = recommend(hw({ ram_total: 8 * GB }), catalog);
    expect(r.model).toBe("qwen3-1.7b");
    expect(r.runtime).toBe("runtime-cpu");
    expect(r.gpuLayers).toBe(0);
    expect(r.threads).toBe(4);
  });
  it("picks the standard model with 16 GB, and the large one with a big graphics card", () => {
    expect(recommend(hw({}), catalog).model).toBe("qwen3-4b");
    const big = recommend(hw({ ram_total: 32 * GB, gpus: [{ name: "RTX", vram: 12 * GB, integrated: false }] }), catalog);
    expect(big.model).toBe("qwen3-8b");
    expect(big.runtime).toBe("runtime-vulkan");
    expect(big.gpuLayers).toBe(99);
  });
  it("ignores integrated graphics", () => {
    const r = recommend(hw({ ram_total: 8 * GB, gpus: [{ name: "Intel", vram: 128 * 1024 ** 2, integrated: true }] }), catalog);
    expect(r.runtime).toBe("runtime-cpu");
    expect(r.model).toBe("qwen3-1.7b");
  });
  it("steps down, or offers nothing, when the disk is too full", () => {
    expect(recommend(hw({ disk_free: 4 * GB }), catalog).model).toBe("qwen3-1.7b");
    expect(recommend(hw({ disk_free: 2 * GB }), catalog).model).toBeNull();
  });
  it("knows when a model is bigger than recommended", () => {
    const r = recommend(hw({ ram_total: 8 * GB }), catalog);
    expect(aboveTier({ tier: "standard" } as any, r)).toBe(true);
    expect(aboveTier({ tier: "small" } as any, r)).toBe(false);
  });
});

describe("humanize", () => {
  it("rewrites sizes and dates so a small model never converts numbers", () => {
    const out = humanize({ size: 1536, total_size: 5 * GB, files: 12, modified: 1767225600, items: [{ wasted: 2048 }] }) as any;
    expect(out.size).toBe("1.50 KB");
    expect(out.total_size).toBe("5.00 GB");
    expect(out.files).toBe(12);
    expect(out.modified).toBe("2026-01-01");
    expect(out.items[0].wasted).toBe("2.00 KB");
  });
});

describe("stripThinking", () => {
  it("drops Qwen's thinking blocks", () => {
    expect(stripThinking("<think>\n\n</think>\n\nHello")).toBe("Hello");
    expect(stripThinking("<think>partial")).toBe("");
  });
});

describe("plain", () => {
  it("writes tool results as readable lines with single backslashes", () => {
    const out = plain({ path: "D:\\Dev\\app", size: "1.50 GB", tags: ["a", "b"], items: [{ name: "x", size: "2 MB" }], none: null });
    expect(out).toBe("path: D:\\Dev\\app\nsize: 1.50 GB\ntags: a, b\nitems:\n  - name: x\n    size: 2 MB\nnone: none");
  });

  it("uses a 4 GB laptop card that reports a little under 4 GB", () => {
    const r = recommend(hw({ ram_total: 16 * GB, gpus: [{ name: "RTX 3050 Laptop", vram: 3.87 * GB, integrated: false }] }), catalog);
    expect(r.runtime).toBe("runtime-vulkan");
    expect(r.model).toBe("qwen3-4b");
    expect(gpuLayersFor(r, { id: "qwen3-4b", size: 2.33 * GB })).toBe(99);
    expect(gpuLayersFor(r, { id: "qwen3-8b", size: 4.68 * GB })).toBeGreaterThan(0);
    expect(gpuLayersFor(r, { id: "qwen3-8b", size: 4.68 * GB })).toBeLessThan(36);
  });
});
