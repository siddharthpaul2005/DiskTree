import { existsSync } from "node:fs";
import { join } from "node:path";
import { expect, test, type Page } from "@playwright/test";

const fixture = process.env.E2E_FIXTURE!;

async function scanFixture(page: Page, path = fixture) {
  await page.goto("");
  await expect(page.getByRole("heading", { name: "Your storage" })).toBeVisible();
  await page.getByLabel("Folder path").fill(path);
  await page.getByRole("button", { name: "Scan folder" }).click();
  // Finishing a scan opens the overview
  await expect(page.getByRole("heading", { name: /^Overview of / })).toBeVisible({ timeout: 30_000 });
}

/** Opens a page listed under "More tools". */
async function openTool(page: Page, name: string) {
  await page.getByRole("button", { name: "More tools" }).click();
  await page.getByRole("button", { name }).first().click();
}

test.describe.configure({ mode: "serial" });

test("home lists drives and connects to the engine", async ({ page }) => {
  await page.goto("");
  await expect(page.getByRole("heading", { name: "Your storage" })).toBeVisible();
  await expect(page.getByText("Engine not responding")).toHaveCount(0);
  // At least one drive card with a scan button
  await expect(page.getByRole("button", { name: /^Scan [A-Z]:$/ }).first()).toBeVisible();
  // Result pages stay disabled until something is scanned
  await expect(page.getByRole("button", { name: "Overview" })).toBeDisabled();
});

test("home offers a whole-PC scan and folder quick picks", async ({ page }) => {
  await page.goto("");
  await expect(page.getByRole("button", { name: "Scan whole PC" })).toBeEnabled();
  // Clicking a quick pick fills the folder path with that folder
  const pick = page.locator(".places .place").first();
  await expect(pick).toBeVisible();
  const path = await pick.getAttribute("title");
  await pick.click();
  await expect(page.getByLabel("Folder path")).toHaveValue(path!);
  await expect(pick).toHaveClass(/active/);
});

test("scanning a folder shows the ranked overview", async ({ page }) => {
  await scanFixture(page);
  // 4,000,000+1,000,000+3,000,000+20,000+600,000+4,000+2,000,000+1,000 = 10,625,000 bytes
  await expect(page.locator(".stat").filter({ hasText: "Total size" })).toContainText("10.1 MB");
  await expect(page.locator(".stat").filter({ hasText: "Files" }).first()).toContainText("8");
  const rows = page.locator(".rows .row");
  await expect(rows.nth(0)).toContainText("Videos");
  await expect(rows.nth(1)).toContainText("Games");
  await expect(rows.nth(2)).toContainText("Downloads");
  await expect(page.getByText("holiday-2025.mp4", { exact: true })).toBeVisible();
  await expect(page.getByText("Videos", { exact: true }).last()).toBeVisible(); // file type category
  // A folder scan shows its drive's space: the folder, the rest, and what's free
  const space = page.locator("section").filter({ has: page.getByRole("heading", { name: /in total/ }) });
  await expect(space).toContainText("This folder");
  await expect(space).toContainText("Rest of the drive");
  await expect(space).toContainText("Free");
  await expect(page.locator(".foot-meta")).toContainText("free");
  await expect(page.locator(".stat").filter({ hasText: "Space left" })).toContainText("free of");
});

test("explore drills into folders and stays in sync", async ({ page }) => {
  await scanFixture(page);
  await page.getByRole("button", { name: "Explore" }).first().click();
  await expect(page.getByRole("heading", { name: "Explore" })).toBeVisible();
  await expect(page.locator(".sunburst path.arc").first()).toBeVisible();

  // Hovering a list row highlights its arcs
  const gamesRow = page.locator(".list-card .row", { hasText: "Games" });
  await gamesRow.hover();
  await expect(page.locator(".sunburst")).toHaveClass(/has-hot/);
  await expect(page.locator(".center-label")).toContainText("Games");

  // Clicking drills in; breadcrumb and list follow
  await gamesRow.click();
  await expect(page.locator(".crumb.current")).toHaveText("Games");
  await expect(page.locator(".list-card .row").first()).toContainText("big-world");

  // Up one level returns to the scan root
  await page.getByRole("button", { name: "Up one level" }).click();
  await expect(page.locator(".list-card .row").first()).toContainText("Videos");
});

test("path flow draws columns and re-roots on click", async ({ page }) => {
  await scanFixture(page);
  await openTool(page, "Path flow");
  await expect(page.getByRole("heading", { name: "Path flow" })).toBeVisible();
  const cells = page.locator(".icicle-cell");
  await expect(cells.first()).toBeVisible();
  await page.locator(".icicle-cell", { hasText: "Videos" }).first().click();
  await expect(page.locator(".crumb.current")).toHaveText("Videos");
  await expect(page.locator(".icicle-cell", { hasText: "holiday-2025.mp4" })).toBeVisible();
});

test("search finds files and folders by name", async ({ page }) => {
  await scanFixture(page);
  await page.getByRole("button", { name: "Search" }).click();
  await page.getByLabel("Search by name").fill("report");
  await expect(page.locator(".mini-row", { hasText: "report-final.pdf" })).toBeVisible();
  await page.getByLabel("Search by name").fill("big-world");
  await expect(page.getByRole("tab", { name: /Folders/ })).toContainText("1");
  await expect(page.locator(".mini-row", { hasText: "big-world" })).toBeVisible();
});

test("snapshots save, compare and delete", async ({ page }) => {
  await scanFixture(page);
  await openTool(page, "Snapshots");
  await page.getByLabel("Snapshot label").fill("E2E baseline");
  await page.getByRole("button", { name: "Save snapshot" }).click();
  const row = page.locator(".snap-row", { hasText: "E2E baseline" });
  await expect(row).toBeVisible();
  await expect(row).toContainText("Same folder as current scan");

  await row.getByRole("button", { name: /Compare/ }).click();
  await expect(page.getByRole("heading", { name: /What changed since E2E baseline/ })).toBeVisible();
  await expect(page.locator(".stat").filter({ hasText: "Net change" })).toContainText("0 B");

  await row.getByRole("button", { name: "Delete snapshot" }).click();
  await page.getByRole("dialog").getByRole("button", { name: "Delete snapshot" }).click();
  await expect(row).toHaveCount(0);
});

test("a bad path shows a clear error", async ({ page }) => {
  await page.goto("");
  await page.getByLabel("Folder path").fill("Z:\\definitely\\not\\here");
  await page.getByRole("button", { name: "Scan folder" }).click();
  await expect(page.locator(".toast.error")).toBeVisible();
});

const cleanup = process.env.E2E_CLEANUP!;

test("overview classifies space and points to cleanup", async ({ page }) => {
  await scanFixture(page, cleanup);
  await expect(page.getByRole("heading", { name: "What it is" })).toBeVisible();
  await expect(page.locator(".role-grid")).toContainText("Rebuildable");
  await expect(page.locator(".banner.cta")).toContainText("You can free");
});

test("the knowledge graph connects a project to its build output", async ({ page }) => {
  await scanFixture(page, cleanup);
  await openTool(page, "Knowledge graph");
  await expect(page.getByRole("heading", { name: "Knowledge graph" })).toBeVisible();
  await page.getByRole("tab", { name: /Projects/ }).click();
  await page.locator(".graph-row", { hasText: "web-app" }).click();
  const detail = page.locator(".graph-detail");
  await expect(detail.locator(".graph-title")).toHaveText("web-app");
  await expect(detail).toContainText("Build output it makes");
  // Following the link opens the folder, with what removing it would do
  await detail.locator(".graph-link", { hasText: "node_modules" }).click();
  await expect(detail.locator(".graph-title")).toHaveText("node_modules");
  await expect(detail).toContainText("If you remove it");
  await expect(detail.locator(".graph-trail")).toContainText("web-app");
});

test("the Atlas flies between items, goes back and up, and plans a removal without touching anything", async ({ page }) => {
  const nm = join(cleanup, "web-app", "node_modules");
  await scanFixture(page, cleanup);
  await openTool(page, "Knowledge graph");
  await page.getByRole("tab", { name: /Projects/ }).click();
  await page.locator(".graph-row", { hasText: "web-app" }).click();
  await page.locator(".graph-detail").getByRole("button", { name: "View in the Atlas" }).click();

  const atlas = page.getByLabel("Atlas", { exact: true });
  await expect(atlas.locator(".atlas-panel-name")).toHaveText("web-app");
  // Fly to the project's build output
  await atlas.locator(".atlas-node", { hasText: "node_modules" }).first().click();
  await expect(atlas.locator(".atlas-panel-name")).toHaveText("node_modules");
  await expect(atlas.locator(".atlas-panel")).toContainText("If you remove it");
  // Up goes to the folder that holds it, Back returns
  await atlas.getByRole("button", { name: "Up", exact: true }).click();
  await expect(atlas.locator(".atlas-panel-name")).toHaveText("web-app");
  await atlas.getByRole("button", { name: "Back" }).click();
  await expect(atlas.locator(".atlas-panel-name")).toHaveText("node_modules");

  // Planning shows the freed space; nothing changes until it's reviewed
  await atlas.getByRole("button", { name: "Add to the removal plan" }).click();
  const tray = page.getByRole("region", { name: "Removal plan" });
  await expect(tray).toContainText("node_modules");
  await expect(tray).toContainText("freed");
  expect(existsSync(nm)).toBe(true);
  await tray.getByRole("button", { name: "Review and remove…" }).click();
  await expect(page.getByRole("dialog", { name: "Move to the Recycle Bin?" })).toBeVisible();
  await page.getByRole("dialog").getByRole("button", { name: "Cancel" }).click();
  expect(existsSync(nm)).toBe(true);

  // Esc leaves the Atlas
  await page.keyboard.press("Escape");
  await expect(page.getByRole("heading", { name: "Knowledge graph" })).toBeVisible();
});

test("clean up recycles a suggestion and activity undoes it", async ({ page }) => {
  const nm = join(cleanup, "web-app", "node_modules");
  await scanFixture(page, cleanup);
  await page.getByRole("button", { name: "Clean up" }).first().click();
  await expect(page.getByRole("heading", { name: "Clean up" })).toBeVisible();
  const item = page.locator(".sugg", { hasText: "node_modules" });
  await expect(item).toBeVisible();
  await expect(item).toContainText("web-app");
  // Your own photos are never suggested
  await expect(page.locator(".sugg", { hasText: "beach.jpg" })).toHaveCount(0);

  await item.getByRole("checkbox").check();
  await page.getByRole("button", { name: /Move to Recycle Bin/ }).click();
  const dialog = page.getByRole("dialog", { name: "Move to the Recycle Bin?" });
  await expect(dialog).toContainText("node_modules");
  await dialog.getByRole("button", { name: /^Move / }).click();
  await expect(page.locator(".toast")).toContainText("Freed");
  expect(existsSync(nm)).toBe(false);

  await page.getByRole("button", { name: "Activity" }).click();
  const row = page.locator(".activity").first();
  await expect(row).toContainText("Done");
  await row.getByRole("button", { name: "Undo" }).click();
  await page.getByRole("dialog").getByRole("button", { name: "Undo" }).click();
  await expect(page.locator(".activity").first()).toContainText("Undone");
  expect(existsSync(join(nm, "left-pad", "index.js"))).toBe(true);
});

test("duplicates finds identical files by content", async ({ page }) => {
  await scanFixture(page, cleanup);
  await page.getByRole("button", { name: "Duplicates" }).click();
  await page.getByRole("button", { name: "Find duplicates" }).click();
  const group = page.locator(".dup-group");
  await expect(group).toHaveCount(1, { timeout: 20_000 });
  await expect(group).toContainText("2 copies");
  await expect(group.locator(".dup-file.keep")).toHaveCount(1);
  await expect(page.locator(".stat").filter({ hasText: "Wasted by copies" })).toContainText("1.91 MB");
});

test("trends shows each drive", async ({ page }) => {
  await page.goto("");
  await openTool(page, "Trends");
  await expect(page.getByRole("heading", { name: "Trends" })).toBeVisible();
  await expect(page.locator("section[aria-label^='Drive ']").first()).toBeVisible();
  await expect(page.getByRole("heading", { name: "Tracking" })).toBeVisible();
});

test("connect your AI shows how to add the read-only connector", async ({ page }) => {
  await page.goto("");
  await openTool(page, "Connect your AI");
  await expect(page.getByRole("heading", { name: "Connect your AI" })).toBeVisible();
  await expect(page.locator(".copy-block").first()).toContainText("claude mcp add disktree");
  await expect(page.locator(".copy-block").filter({ hasText: '"args": [' })).toHaveCount(1);
  await expect(page.locator(".copy-block").filter({ hasText: "claude plugin install disktree@disktree" })).toHaveCount(1);
  await expect(page.getByText("It can't remove, move or change any file", { exact: false })).toBeVisible();
});

test("ask disktree explains the built-in AI needs the desktop app", async ({ page }) => {
  await page.goto("");
  await page.getByRole("button", { name: "Ask DiskTree" }).click();
  await expect(page.getByRole("heading", { name: "Ask DiskTree" })).toBeVisible();
  await expect(page.getByText("Works in the DiskTree app")).toBeVisible();
  await page.getByRole("button", { name: "connect an AI app you already have" }).click();
  await expect(page.getByRole("heading", { name: "Connect your AI" })).toBeVisible();
});

test("disk health shows each disk with a verdict", async ({ page }) => {
  await page.goto("");
  await openTool(page, "Disk health");
  await expect(page.getByRole("heading", { name: "Disk health" })).toBeVisible();
  await expect(page.locator(".health-card").first()).toBeVisible({ timeout: 15000 });
  await expect(page.locator(".health-card .badge").first()).toHaveText(/Good|Keep an eye on it|Back up now|Unknown/);
});

test("widgets page explains widgets need the desktop app", async ({ page }) => {
  await page.goto("");
  await openTool(page, "Widgets");
  await expect(page.getByRole("heading", { name: "Widgets" })).toBeVisible();
  await expect(page.getByText("Desktop widgets need the desktop app.")).toBeVisible();
});

test("every menu item is reachable in a small window, and Home hands a question to Ask DiskTree", async ({ page }) => {
  await page.setViewportSize({ width: 1280, height: 620 });
  await page.goto("");
  await page.getByRole("button", { name: "More tools" }).click();
  // The last menu item can be scrolled into view and opened
  const connect = page.locator(".nav-item", { hasText: "Connect your AI" });
  await connect.scrollIntoViewIfNeeded();
  await expect(connect).toBeInViewport();
  // Ask DiskTree stays pinned at the top
  await expect(page.locator(".ask-btn")).toBeInViewport();
  await page.getByLabel("Ask DiskTree a question").fill("What can I clean safely?");
  await page.getByRole("button", { name: "Ask", exact: true }).click();
  await expect(page.locator(".page-title")).toHaveText("Ask DiskTree");
  await expect(page.locator(".banner")).toContainText("What can I clean safely?");
  // Ctrl+K opens it from any page
  await page.locator(".nav-item", { hasText: "Home" }).click();
  await page.keyboard.press("Control+k");
  await expect(page.locator(".page-title")).toHaveText("Ask DiskTree");
});
