import { useEffect, useRef, useState } from "react";
import { useApp } from "../state";
import { ai, gpuLayersFor, guessFolder, recommend, summariseGrowth, type FolderGuess } from "../lib/ai";
import { formatBytes } from "../lib/format";
import { IconSpark } from "./Icons";

// Small AI helpers for other screens. They appear only when the built-in AI
// is set up, and they only explain: nothing here changes what DiskTree
// considers safe.

let cached: Promise<{ start: () => Promise<number> } | null> | null = null;

/** The local model, if one is downloaded; null otherwise. Checked once per session. */
function localModel(api: ReturnType<typeof useApp>["api"]) {
  if (!ai.available) return Promise.resolve(null);
  cached ??= (async () => {
    try {
      const s = await ai.status();
      const hw = await api.aiHardware(s.dir);
      const models = s.items.filter((i) => i.kind === "model");
      const rec = recommend(hw, models);
      const runtime = s.items.find((i) => i.id === rec.runtime && i.installed);
      const model = models.find((m) => m.installed && m.id === rec.model) ?? models.find((m) => m.installed);
      if (!runtime || !model) return null;
      return { start: () => ai.start(model.id, runtime.id, rec.threads, gpuLayersFor(rec, model)) };
    } catch {
      return null;
    }
  })();
  return cached;
}

/** Forget the cached check (after the AI is set up or removed). */
export function resetLocalModel() { cached = null; }

function useLocalModel() {
  const { api } = useApp();
  const [m, setM] = useState<{ start: () => Promise<number> } | null>(null);
  useEffect(() => { let live = true; localModel(api).then((x) => live && setM(x)); return () => { live = false; }; }, [api]);
  return m;
}

const KIND_TEXT: Record<FolderGuess["kind"], string> = {
  "your files": "your own files", "app data": "an app's data", cache: "a cache", game: "a game",
  development: "development files", backup: "a backup", "media library": "a media library", system: "part of Windows", unknown: "unknown",
};

/** "What is this?" for a folder DiskTree's rules don't recognise. */
export function FolderGuessButton({ path, size }: { path: string; size: number }) {
  const { api, notify } = useApp();
  const model = useLocalModel();
  const [state, setState] = useState<"idle" | "busy" | "done">("idle");
  const [guess, setGuess] = useState<FolderGuess | null>(null);
  const abort = useRef<AbortController | null>(null);

  useEffect(() => { setState("idle"); setGuess(null); abort.current?.abort(); }, [path]);
  if (!model) return null;

  const run = async () => {
    setState("busy");
    abort.current = new AbortController();
    try {
      const node = await api.node(path, 1, 30, 0);
      const children = (node.children ?? []).map((c) => ({ name: c.name, type: c.type, size: formatBytes(c.size) }));
      const port = await model.start();
      setGuess(await guessFolder(port, { path, size: formatBytes(size), children }, abort.current.signal));
      setState("done");
    } catch (e: any) {
      if (e?.name !== "AbortError") notify("The AI couldn't answer: " + e.message, true);
      setState("idle");
    }
  };

  if (state === "done" && guess) {
    return (
      <div className="ai-guess" role="note">
        <div className="ai-guess-head">
          <IconSpark /> <b>AI guess</b>
          <span className={"badge " + (guess.confidence === "high" ? "good" : guess.confidence === "medium" ? "accent" : "")}>{guess.confidence} confidence</span>
        </div>
        <p>{guess.what}</p>
        <p className="muted">
          Looks like {KIND_TEXT[guess.kind] ?? guess.kind}{guess.made_by && guess.made_by !== "unknown" ? `, made by ${guess.made_by}` : ""}.
          {guess.can_be_rebuilt ? " The app would probably rebuild it." : ""}
        </p>
        <p className="muted ai-guess-foot">A guess from its name and contents. It doesn't change what DiskTree considers safe to remove.</p>
      </div>
    );
  }
  return (
    <button className="btn small ai-ask" onClick={run} disabled={state === "busy"}>
      <IconSpark /> {state === "busy" ? "Asking the AI…" : "What is this? Ask the AI"}
    </button>
  );
}

/** Plain-words summary of what grew, from a snapshot comparison. */
export function GrowthSummary({ diff }: { diff: unknown }) {
  const { notify } = useApp();
  const model = useLocalModel();
  const [text, setText] = useState("");
  const [busy, setBusy] = useState(false);
  if (!model) return null;
  const run = async () => {
    setBusy(true);
    setText("");
    try {
      const port = await model.start();
      setText(await summariseGrowth(port, diff, setText));
    } catch (e: any) {
      notify("The AI couldn't answer: " + e.message, true);
    } finally {
      setBusy(false);
    }
  };
  return text ? (
    <div className="ai-guess" role="note">
      <div className="ai-guess-head"><IconSpark /> <b>In plain words</b></div>
      <p className="selectable">{text}</p>
    </div>
  ) : (
    <button className="btn small ai-ask" onClick={run} disabled={busy}>
      <IconSpark /> {busy ? "Asking the AI…" : "Explain in plain words"}
    </button>
  );
}
