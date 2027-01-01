import { useCallback, useEffect, useState, type ReactNode } from "react";
import { useApp } from "../state";
import { isTauri, pickFolder, widgetAdd, widgetRemove, widgetsList, type WidgetKind, type WidgetSpec } from "../lib/platform";
import type { Drive } from "../lib/types";
import { Empty, PageHead } from "../components/common";
import { IconBroom, IconClose, IconDrive, IconFile, IconFolder, IconSpark, IconSunburst, IconTrend, IconWidget } from "../components/Icons";

const KINDS: { kind: WidgetKind; title: string; text: string; icon: ReactNode }[] = [
  { kind: "drives", title: "All drives", text: "A bar for every drive, with the space left.", icon: <IconDrive /> },
  { kind: "drive", title: "Drive ring", text: "One drive, large. Pick which one.", icon: <IconSunburst /> },
  { kind: "cleanup", title: "Space to free", text: "How much you can clean up, one click from doing it.", icon: <IconBroom /> },
  { kind: "largest", title: "Biggest files", text: "The five biggest files in your last scan.", icon: <IconFile /> },
  { kind: "trend", title: "Filling up", text: "How fast each drive is filling, and when it will be full.", icon: <IconTrend /> },
  { kind: "folder", title: "Watch a folder", text: "One folder's size and how much it has grown.", icon: <IconFolder /> },
  { kind: "health", title: "Disk health", text: "Is each disk OK? Its life left and temperature.", icon: <IconWidget /> },
  { kind: "ask", title: "Ask DiskTree", text: "Type a question straight from your desktop.", icon: <IconSpark /> },
];

/** Add and remove desktop widgets: small panels that live on the desktop. */
export function WidgetsView() {
  const { api, notify } = useApp();
  const [drives, setDrives] = useState<Drive[]>([]);
  useEffect(() => { api.drives().then((d) => setDrives(d.filter((x) => x.ready && x.total > 0 && x.type !== "cdrom"))).catch(() => {}); }, [api]);
  const [list, setList] = useState<WidgetSpec[]>([]);

  const refresh = useCallback(() => { widgetsList().then(setList).catch(() => {}); }, []);
  useEffect(() => {
    refresh();
    if (!isTauri) return;
    let off: (() => void) | undefined;
    import("@tauri-apps/api/event").then(({ listen }) => listen("widget-changed", refresh)).then((u) => { off = u; });
    return () => off?.();
  }, [refresh]);

  const add = async (kind: WidgetKind, path?: string) => {
    try {
      if (kind === "folder") {
        const p = await pickFolder("Choose a folder to watch");
        if (!p) return;
        path = p;
      }
      await widgetAdd(kind, path);
      refresh();
    } catch (e: any) {
      notify(e?.message ?? String(e), true);
    }
  };

  const remove = async (id: string) => { await widgetRemove(id); refresh(); };
  const label = (w: WidgetSpec) => w.kind === "folder" ? w.path ?? "Folder"
    : (KINDS.find((k) => k.kind === w.kind)?.title ?? w.kind) + (w.kind === "drive" && w.path ? ` ${w.path.replace(/\\$/, "")}` : "");

  return (
    <>
      <PageHead title="Widgets" sub="Small panels that sit on your desktop. Drag one by its title to move it." />
      <div className="page">
        {!isTauri ? (
          <section className="glass card">
            <Empty icon={<IconWidget />} title="Works in the DiskTree app">Desktop widgets need the desktop app.</Empty>
          </section>
        ) : (
          <>
            <div className="connect-grid widget-grid">
              {KINDS.map((k) => {
                const has = k.kind !== "folder" && k.kind !== "drive" && list.some((w) => w.kind === k.kind);
                return (
                  <section key={k.kind} className="glass card widget-kind">
                    <div className="widget-kind-head">{k.icon}<h2 className="card-title">{k.title}</h2></div>
                    <p className="muted">{k.text}</p>
                    {k.kind === "drive" ? (
                      <div className="widget-kind-drives">
                        {drives.map((d) => {
                          const on = list.some((w) => w.kind === "drive" && w.path?.toUpperCase() === d.root.toUpperCase());
                          return <button key={d.root} className="btn small" disabled={on} onClick={() => add("drive", d.root)}
                            aria-label={`Add a ring for ${d.root}`}>{d.root.replace(/\\$/, "")}{on ? " added" : ""}</button>;
                        })}
                      </div>
                    ) : (
                      <button className="btn small" disabled={has} onClick={() => add(k.kind)}>{has ? "On your desktop" : k.kind === "folder" ? "Choose a folder" : "Add to desktop"}</button>
                    )}
                  </section>
                );
              })}
            </div>
            <section className="glass card">
              <div className="card-head"><h2 className="card-title">On your desktop</h2></div>
              {list.length === 0 ? <p className="muted">No widgets yet.</p> : (
                <ul className="widget-list">
                  {list.map((w) => (
                    <li key={w.id}>
                      {KINDS.find((k) => k.kind === w.kind)?.icon}
                      <span className="grow ellipsis" title={label(w)}>{label(w)}</span>
                      <button className="btn small" onClick={() => remove(w.id)} aria-label={`Remove ${label(w)}`}><IconClose /> Remove</button>
                    </li>
                  ))}
                </ul>
              )}
            </section>
          </>
        )}
      </div>
    </>
  );
}
