import { describe, expect, it } from "vitest";
import { cards, fan, folderData, folderId, graphData, growthOf, MAX_PER_GROUP, within } from "./atlas";
import type { GraphDetail, NodeResponse } from "./types";

const dir = (path: string, size: number) => ({
  type: "dir" as const, name: path.split("\\").pop()!, path, size, files: 1, dirs: 0, modified: 0, pct: 0, denied: false,
});

const folder = (n: number): NodeResponse => ({
  ...dir("D:\\Dev\\Projects", 1e9),
  breadcrumb: [{ name: "D:\\", path: "D:\\" }, { name: "Dev", path: "D:\\Dev" }, { name: "Projects", path: "D:\\Dev\\Projects" }],
  children: Array.from({ length: n }, (_, i) => dir(`D:\\Dev\\Projects\\p${i}`, (n - i) * 1e6)),
});

describe("atlas", () => {
  it("makes folder ids the way the engine does", () => {
    expect(folderId("D:/Dev/Projects/")).toBe("folder:d:\\dev\\projects");
    expect(folderId("C:\\")).toBe("folder:c:\\");
  });

  it("puts the parent above and the contents around a folder", () => {
    const d = folderData(folder(5), null, 2e9);
    expect(d.groups[0].id).toBe("up");
    expect(d.groups[0].nodes[0].path).toBe("D:\\Dev");
    expect(d.groups.find((g) => g.id === "inside")!.nodes).toHaveLength(5);
  });

  it("draws the biggest items and counts the rest", () => {
    const d = folderData(folder(MAX_PER_GROUP + 4), null, 2e9);
    const inside = d.groups.find((g) => g.id === "inside")!;
    expect(inside.nodes).toHaveLength(MAX_PER_GROUP);
    expect(inside.hidden).toBe(4);
    expect(inside.nodes[0].name).toBe("p0");
  });

  it("leaves out the meaningless 'not classified' link", () => {
    const g: GraphDetail = {
      id: "folder:d:\\dev\\projects", kind: "folder", name: "Projects", size: 1e9, out_count: 1, in_count: 0, in: [],
      out: [{ id: "role:unknown", kind: "role", name: "Not classified", size: 5e9, rel: "has_role" }],
    } as unknown as GraphDetail;
    const d = folderData(folder(2), g, 2e9);
    expect(d.groups.find((x) => x.id === "what")).toBeUndefined();
  });

  it("shows what an app keeps", () => {
    const g = {
      id: "owner:docker", kind: "owner", name: "Docker", size: 6e9, out_count: 2, in_count: 0, in: [],
      out: [
        { id: "folder:c:\\docker", kind: "folder", name: "Docker", path: "C:\\Docker", size: 5e9, rel: "owns" },
        { id: "folder:c:\\docker2", kind: "folder", name: "Docker2", path: "C:\\Docker2", size: 1e9, rel: "owns" },
      ],
    } as unknown as GraphDetail;
    const d = graphData(g, 1e10);
    expect(d.groups[0].title).toBe("Folders it keeps");
    expect(d.groups[0].nodes[0].focus).toEqual({ kind: "folder", path: "C:\\Docker" });
  });

  it("keeps the fan on screen with room for labels, at every window size", () => {
    for (const [w, h] of [[600, 430], [900, 640], [1500, 980]]) {
      for (const count of [1, 5, 60]) {
        const f = fan(count, 0, w, h);
        const right = f.card.x + f.card.w;
        for (const s of f.slots) {
          expect(s.x).toBeGreaterThan(right + 20);
          expect(s.x).toBeLessThanOrEqual(w - 150);
          expect(s.y).toBeGreaterThan(20);
          expect(s.y).toBeLessThan(h - 20);
        }
      }
    }
  });

  it("scrolls through every item and stops at the ends", () => {
    const f = fan(60, 0, 900, 640);
    expect(f.maxScroll).toBe(60 - f.rows);
    expect(f.slots[0].fade).toBe(1);
    expect(f.slots.at(-1)!.fade).toBeLessThan(1);
    const end = fan(60, 999, 900, 640);
    expect(end.slots.at(-1)!.index).toBe(59);
    expect(end.slots.at(-1)!.fade).toBe(1);
  });

  it("gives every group but the parent a card, contents first", () => {
    const d = folderData(folder(3), null, 2e9);
    const extra = within("clean", "Can be cleaned", "D:\\Dev\\Projects", [
      { key: "a", focus: null, name: "a", size: 1, kind: "folder", path: "D:\\Dev\\Projects\\a" },
      { key: "b", focus: null, name: "b", size: 9, kind: "folder", path: "D:\\Dev\\ProjectsOther\\b" },
    ]);
    expect(extra.nodes.map((n) => n.key)).toEqual(["a"]);
    expect(cards(d, [extra]).map((g) => g.id)).toEqual(["inside", "clean"]);
  });

  it("adds up what changed inside a folder", () => {
    const g = { since: 0, files: [
      { path: "d:\\dev\\projects\\a\\x.bin", delta: 300 },
      { path: "d:\\dev\\projects\\b.bin", delta: -100 },
      { path: "d:\\dev\\projectsx\\c.bin", delta: 999 },
    ] };
    expect(growthOf(g, "D:\\Dev\\Projects")).toBe(200);
    expect(growthOf(g, "D:\\Dev\\Projects\\a")).toBe(300);
  });
});
