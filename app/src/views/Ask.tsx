import { useCallback, useEffect, useRef, useState } from "react";
import { useApp } from "../state";
import {
  ai, aboveTier, ask, gpuLayersFor, recommend, toolLabel,
  type AiStatus, type CatalogItem, type ChatMessage, type Hardware, type Recommendation, type ToolStep,
} from "../lib/ai";
import { formatBytes, formatPct } from "../lib/format";
import { openExternal } from "../lib/platform";
import { ConfirmDialog } from "../components/actions";
import { Empty, LoadError, Loading, PageHead } from "../components/common";
import { IconSpark, IconTrash } from "../components/Icons";
import { resetLocalModel } from "../components/AiAssist";
import { peekPendingQuestion, takePendingQuestion } from "../lib/pendingQuestion";

/** Opens a prefilled report. It holds no question or answer: the person decides what to paste in. */
const REPORT_ANSWER = "https://github.com/siddharthpaul2005/DiskTree/issues/new?title=" + encodeURIComponent("AI answer problem") +
  "&body=" + encodeURIComponent("What did you ask?\n\nWhat was wrong or inappropriate in the answer?\n\n(This page is public: leave out private folder names.)");

const SUGGESTED = [
  "Why is my C: drive so full?",
  "What can I safely clean up?",
  "Which apps take the most space?",
  "What grew lately?",
  "Do I have duplicate files?",
];

interface Turn { role: "user" | "assistant"; text: string; steps: ToolStep[] }

/**
 * Ask DiskTree: the built-in AI. Sets up a model that fits this PC, then
 * answers questions from DiskTree's own read-only tools.
 */
export function AskView() {
  const { api, go } = useApp();
  const [status, setStatus] = useState<AiStatus | null>(null);
  const [hw, setHw] = useState<Hardware | null>(null);
  const [error, setError] = useState<string | null>(null);
  const [attempt, setAttempt] = useState(0);
  const [choice, setChoice] = useState<string | null>(null);
  const [setup, setSetup] = useState(false);

  const refresh = useCallback(async () => {
    try { setStatus(await ai.status()); } catch (e: any) { setError(e.message); }
  }, []);

  useEffect(() => {
    if (!ai.available) return;
    let live = true;
    setError(null);
    ai.status().then(async (s) => {
      if (!live) return;
      setStatus(s);
      setHw(await api.aiHardware(s.dir));
    }).catch((e) => live && setError(e?.message ?? String(e)));
    return () => { live = false; };
  }, [api, attempt]);

  // Poll while something downloads
  const downloading = !!status?.download && ["downloading", "verifying", "unpacking"].includes(status.download.state);
  useEffect(() => {
    if (!downloading) return;
    const t = window.setInterval(refresh, 500);
    return () => window.clearInterval(t);
  }, [downloading, refresh]);

  const models = status?.items.filter((i) => i.kind === "model") ?? [];
  const rec: Recommendation | null = hw ? recommend(hw, models) : null;
  const installedModel = models.find((m) => m.installed && m.id === choice) ?? models.find((m) => m.installed && m.id === rec?.model) ?? models.find((m) => m.installed);
  const runtime = status?.items.find((i) => i.id === rec?.runtime);
  const ready = !!installedModel && !!runtime?.installed;

  return (
    <>
      <PageHead
        title="Ask DiskTree"
        sub="Ask about your storage in your own words. It runs on this PC and can't delete anything."
      />
      <div className="page">
        {peekPendingQuestion() && !(ready && !setup) && (
          <div className="banner">
            <IconSpark style={{ width: 18, height: 18, color: "var(--accent)", flex: "none" }} />
            <span className="grow">Your question, “{peekPendingQuestion()}”, will be asked as soon as the AI is ready.</span>
          </div>
        )}
        {!ai.available ? (
          <section className="glass card">
            <Empty icon={<IconSpark />} title="Works in the DiskTree app">
              <p>The built-in AI runs inside the desktop app. You can also <button className="link" onClick={() => go("connect")}>connect an AI app you already have</button>.</p>
            </Empty>
          </section>
        ) : error ? <LoadError message={error} onRetry={() => setAttempt((a) => a + 1)} /> : !status || !hw || !rec ? <Loading /> : ready && !setup ? (
          <>
            <ModelBar status={status} model={installedModel!} rec={rec} onChanged={refresh} onChange={() => setSetup(true)} />
            <Chat key={installedModel!.id} model={installedModel!} rec={rec} />
          </>
        ) : (
          <Setup status={status} hw={hw} rec={rec} initial={installedModel?.id ?? rec.model} onChanged={refresh}
            onDone={(id) => { setChoice(id); setSetup(false); resetLocalModel(); refresh(); }} onBack={ready ? () => setSetup(false) : undefined} />
        )}
      </div>
    </>
  );
}

function Setup({ status, hw, rec, initial, onChanged, onDone, onBack }: {
  status: AiStatus; hw: Hardware; rec: Recommendation; initial: string | null;
  onChanged: () => void; onDone: (model: string) => void; onBack?: () => void;
}) {
  const { notify, go } = useApp();
  const models = status.items.filter((i) => i.kind === "model");
  const [pick, setPick] = useState<string | null>(initial);
  const runtime = status.items.find((i) => i.id === rec.runtime)!;
  const model = models.find((m) => m.id === pick);
  const dl = status.download;
  const busy = !!dl && ["downloading", "verifying", "unpacking"].includes(dl.state);
  const need = (model && !model.installed ? model.size : 0) + (!runtime.installed ? runtime.size : 0);

  // Download the runtime first, then the model
  const queue = useRef<string[]>([]);
  useEffect(() => {
    if (!dl || busy) return;
    if (dl.state === "done" && queue.current.length) {
      const next = queue.current.shift()!;
      ai.download(next).then(onChanged).catch((e) => notify(e.message, true));
    } else if (dl.state === "done") {
      if (pick) onDone(pick);
    } else if (dl.state === "failed") {
      queue.current = [];
    }
  }, [dl?.state, dl?.id]); // eslint-disable-line react-hooks/exhaustive-deps

  const start = async () => {
    if (!model) return;
    const items = [...(!runtime.installed ? [runtime.id] : []), ...(!model.installed ? [model.id] : [])];
    if (!items.length) return onDone(model.id);
    queue.current = items.slice(1);
    try { await ai.download(items[0]); onChanged(); } catch (e: any) { notify(e.message, true); }
  };

  const gpu = hw.gpus.find((g) => !g.integrated);
  return (
    <>
      <section className="glass card">
        <div className="card-head">
          <div>
            <h2 className="card-title">This PC</h2>
            <div className="card-sub">What the built-in AI can use here.</div>
          </div>
        </div>
        <div className="ai-facts">
          <Fact label="Memory" value={formatBytes(hw.ram_total)} note={`${formatBytes(hw.ram_free)} free now`} />
          <Fact label="Processor" value={`${hw.threads} threads`} note={hw.avx2 ? "AVX2: yes" : "AVX2: no"} bad={!hw.avx2} />
          <Fact label="Graphics" value={gpu ? gpu.name : "Built-in only"} note={gpu ? formatBytes(gpu.vram) : "Runs on the processor"} />
          <Fact label="Free space" value={hw.disk_free != null ? formatBytes(hw.disk_free) : "?"} note="Where models are saved" />
        </div>
        <ul className="ai-reasons">{rec.reasons.map((r) => <li key={r}>{r}</li>)}</ul>
      </section>

      {!rec.model ? (
        <section className="glass card">
          <Empty icon={<IconSpark />} title="The built-in AI isn't a good fit for this PC">
            Everything else in DiskTree works as usual. If you use Claude or another AI app, you can{" "}
            <button className="link" onClick={() => go("connect")}>connect it to DiskTree</button> instead.
          </Empty>
        </section>
      ) : (
        <section className="glass card">
          <div className="card-head">
            <div>
              <h2 className="card-title">Choose a model</h2>
              <div className="card-sub">Downloaded once, checked against its fingerprint, and removable any time. All are open models under the Apache-2.0 licence.</div>
            </div>
          </div>
          <div className="ai-models" role="radiogroup" aria-label="Model">
            {models.map((m) => (
              <label key={m.id} className={"ai-model" + (pick === m.id ? " on" : "")}>
                <input type="radio" name="model" checked={pick === m.id} onChange={() => setPick(m.id)} disabled={busy} />
                <span className="grow">
                  <span className="ai-model-name">
                    {m.name}
                    {m.id === rec.model && <span className="badge good">Best for this PC</span>}
                    {aboveTier(m, rec) && <span className="badge warn">May be slow here</span>}
                    {m.installed && <span className="badge">Downloaded</span>}
                  </span>
                  <span className="muted">{m.blurb}</span>
                </span>
                <span className="num">{formatBytes(m.size)}</span>
              </label>
            ))}
          </div>

          {busy && dl ? (
            <div className="ai-progress" role="status">
              <div className="ai-progress-text">
                <span className="grow">
                  {dl.state === "downloading" ? `Downloading ${dl.name}` : dl.state === "verifying" ? `Checking ${dl.name}` : `Unpacking ${dl.name}`}
                </span>
                <span className="num">{formatBytes(dl.done)} of {formatBytes(dl.total)} · {formatPct(dl.total ? dl.done / dl.total : 0)}</span>
              </div>
              <div className="widget-meter"><span style={{ width: `${(dl.total ? dl.done / dl.total : 0) * 100}%`, animation: "none" }} /></div>
              {dl.state === "downloading" && (
                <div className="dialog-foot" style={{ marginTop: 10 }}>
                  <button className="btn small" onClick={() => { queue.current = []; ai.cancel().then(onChanged); }}>Cancel</button>
                </div>
              )}
            </div>
          ) : (
            <div className="dialog-foot">
              {dl?.state === "failed" && <span className="warn-text grow">{dl.error}</span>}
              {onBack && <button className="btn" onClick={onBack}>Back</button>}
              <button className="btn primary" disabled={!model} onClick={start}>
                {need ? `Download ${formatBytes(need)} and turn on` : "Turn on"}
              </button>
            </div>
          )}
        </section>
      )}
    </>
  );
}

function Fact({ label, value, note, bad }: { label: string; value: string; note?: string; bad?: boolean }) {
  return (
    <div className="ai-fact">
      <div className="stat-label">{label}</div>
      <div className={"ai-fact-value ellipsis" + (bad ? " warn-text" : "")} title={value}>{value}</div>
      {note && <div className="muted">{note}</div>}
    </div>
  );
}

function ModelBar({ status, model, rec, onChanged, onChange }: {
  status: AiStatus; model: CatalogItem; rec: Recommendation; onChanged: () => void; onChange: () => void;
}) {
  const { notify } = useApp();
  const [confirm, setConfirm] = useState(false);
  const [removing, setRemoving] = useState(false);
  const running = status.running?.model === model.id;
  const remove = async () => {
    setConfirm(false);
    setRemoving(true);
    try {
      const freed = await ai.remove("all");
      notify(`Removed the built-in AI. Freed ${formatBytes(freed)}.`);
      resetLocalModel();
      onChanged();
    } catch (e: any) { notify(e.message, true); }
    finally { setRemoving(false); }
  };
  return (
    <div className="glass ai-bar">
      <span className={"dot" + (running ? " ok" : "")} />
      <span className="grow">
        <b>{model.name}</b>
        <span className="muted"> · {rec.vram ? "on the graphics card" : `on the processor (${rec.threads} threads)`} · {running ? "loaded" : "loads when you ask"}</span>
      </span>
      <span className="muted num">{formatBytes(status.used)} on disk</span>
      <button className="btn small" onClick={onChange} disabled={removing} title="Download or switch to another model">Change</button>
      <button className="btn small" onClick={() => setConfirm(true)} disabled={removing}>
        <IconTrash /> {removing ? "Removing…" : "Remove"}
      </button>
      {confirm && (
        <ConfirmDialog title="Remove the built-in AI?" confirmLabel={`Remove and free ${formatBytes(status.used)}`} onConfirm={remove} onCancel={() => setConfirm(false)}>
          <p className="muted">
            This deletes the downloaded model and runtime ({formatBytes(status.used)}). DiskTree keeps working as before,
            and you can download the AI again later. Nothing else is affected.
          </p>
        </ConfirmDialog>
      )}
    </div>
  );
}

function Chat({ model, rec }: { model: CatalogItem; rec: Recommendation }) {
  const { api, notify } = useApp();
  const [turns, setTurns] = useState<Turn[]>([]);
  const [history, setHistory] = useState<ChatMessage[]>([]);
  const [input, setInput] = useState("");
  const [busy, setBusy] = useState<"loading" | "thinking" | null>(null);
  const abort = useRef<AbortController | null>(null);
  const end = useRef<HTMLDivElement>(null);

  useEffect(() => { end.current?.scrollIntoView({ block: "end" }); }, [turns]);

  // A question typed on the Home page: ask it as soon as the chat opens
  useEffect(() => {
    const q = takePendingQuestion();
    if (q) send(q);
  }, []); // eslint-disable-line react-hooks/exhaustive-deps

  const send = async (text: string) => {
    const q = text.trim();
    if (!q || busy) return;
    setInput("");
    const userMsg: ChatMessage = { role: "user", content: q };
    const nextHistory = [...history, userMsg];
    setTurns((t) => [...t, { role: "user", text: q, steps: [] }, { role: "assistant", text: "", steps: [] }]);
    const patch = (f: (t: Turn) => Turn) => setTurns((ts) => ts.map((t, i) => (i === ts.length - 1 ? f(t) : t)));
    try {
      setBusy("loading");
      const port = await ai.start(model.id, rec.runtime, rec.threads, gpuLayersFor(rec, model));
      setBusy("thinking");
      abort.current = new AbortController();
      const added = await ask({
        api, port, history: nextHistory, signal: abort.current.signal,
        onText: (t) => patch((x) => ({ ...x, text: t })),
        onStep: (s) => patch((x) => ({ ...x, steps: [...x.steps, s] })),
      });
      const final = added[added.length - 1];
      patch((x) => ({ ...x, text: final.content || x.text }));
      // Keep the conversation short so it fits the model's memory: questions and answers only
      setHistory([...nextHistory, { role: "assistant" as const, content: final.content }].slice(-8));
    } catch (e: any) {
      if (e?.name === "AbortError") patch((x) => ({ ...x, text: x.text + (x.text ? "\n\n" : "") + "(Stopped.)" }));
      else { patch((x) => ({ ...x, text: "Something went wrong: " + e.message })); notify(e.message, true); }
    } finally {
      setBusy(null);
      abort.current = null;
    }
  };

  return (
    <section className="glass card ai-chat">
      {turns.length === 0 ? (
        <div className="ai-empty">
          <IconSpark />
          <p>Ask about your disks. For example:</p>
          <div className="ai-chips">
            {SUGGESTED.map((s) => <button key={s} className="btn small" onClick={() => send(s)}>{s}</button>)}
          </div>
        </div>
      ) : (
        <div className="ai-turns" aria-live="polite">
          {turns.map((t, i) => (
            <div key={i} className={"ai-turn " + t.role}>
              {t.steps.length > 0 && (
                <ul className="ai-steps">
                  {t.steps.map((s, k) => <li key={k} className={s.error ? "warn-text" : ""}>{toolLabel(s)}</li>)}
                </ul>
              )}
              {t.text ? <div className="ai-text selectable">{t.text}</div>
                : t.role === "assistant" && busy && i === turns.length - 1 ? (
                  <div className="ai-text muted ai-wait">{busy === "loading" ? "Loading the model…" : "Thinking…"}</div>
                ) : null}
            </div>
          ))}
          <div ref={end} />
        </div>
      )}
      <form className="ai-input" onSubmit={(e) => { e.preventDefault(); send(input); }}>
        <input className="input" value={input} onChange={(e) => setInput(e.target.value)}
          placeholder="Ask about your storage…" aria-label="Your question" disabled={!!busy} />
        {busy ? (
          <button type="button" className="btn" onClick={() => abort.current?.abort()}>Stop</button>
        ) : (
          <button type="submit" className="btn primary" disabled={!input.trim()}>Ask</button>
        )}
      </form>
      <p className="muted ai-note">Answers come from a small model and can be wrong. Sizes and what-breaks checks come from DiskTree itself. Nothing is removed from here.{" "}
        <button type="button" className="link" onClick={() => openExternal(REPORT_ANSWER)}>Report a bad answer</button></p>
    </section>
  );
}
