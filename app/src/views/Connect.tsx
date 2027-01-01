import { useEffect, useState, type ReactNode } from "react";
import { useApp } from "../state";
import { aiConnectInfo, connectClaudeDesktop, isTauri, type AiConnectInfo } from "../lib/platform";
import { Loading, PageHead } from "../components/common";
import { IconCopy, IconShield, IconSpark } from "../components/Icons";

const PLACEHOLDER = "C:\\Path\\To\\DiskTree\\disktree-engine.exe";

/** What the connected AI can ask DiskTree, in plain words. */
const CAN_DO: [string, string][] = [
  ["Scan", "a folder or the whole PC"],
  ["Explain", "where the space goes, by folder, type of file and role"],
  ["Connect", "which apps keep which folders, and which projects made which build output"],
  ["Find", "apps, projects, folders and files by name"],
  ["Warn", "what removing something would break, and how to get it back"],
  ["Suggest", "what to clean up, with the same risk labels you see here"],
  ["Track", "how your drives fill up and what grew lately"],
  ["Spot", "duplicate files"],
];

const PLUGIN = "claude plugin marketplace add siddharthpaul2005/DiskTree\nclaude plugin install disktree@disktree";

/**
 * Connect an AI app the person already has (Claude Desktop, Claude Code, or
 * any app that runs local MCP servers) to DiskTree's read-only connector.
 */
export function ConnectView() {
  const { notify } = useApp();
  const [info, setInfo] = useState<AiConnectInfo | null | undefined>(undefined);
  const [busy, setBusy] = useState(false);
  const [restart, setRestart] = useState(false);

  useEffect(() => { aiConnectInfo().then(setInfo); }, []);

  const engine = info?.engine ?? PLACEHOLDER;
  const json = JSON.stringify({ mcpServers: { disktree: { command: engine, args: ["mcp"] } } }, null, 2);
  const claudeCode = `claude mcp add disktree -- "${engine}" mcp`;

  const toggleClaude = async (connect: boolean) => {
    setBusy(true);
    try {
      await connectClaudeDesktop(connect);
      setInfo(await aiConnectInfo());
      setRestart(true);
      notify(connect ? "DiskTree was added to Claude Desktop. Restart Claude Desktop to use it." : "DiskTree was removed from Claude Desktop.");
    } catch (e: any) {
      notify(e.message, true);
    } finally {
      setBusy(false);
    }
  };

  return (
    <>
      <PageHead
        title="Connect your AI"
        sub="Already use Claude or another AI app? Connect it here and ask it about your storage."
      />
      <div className="page">
        {info === undefined ? <Loading /> : (
          <>
            {!isTauri && (
              <div className="banner" role="status">
                <span className="grow">Open this page in the DiskTree app to see the exact program path and to set up Claude Desktop in one click.</span>
              </div>
            )}

            <section className="glass card connect-card">
              <div className="card-head">
                <div>
                  <h2 className="card-title">Claude Desktop</h2>
                  <div className="card-sub">
                    {info?.claude_desktop
                      ? info.claude_desktop.connected ? "DiskTree is connected." : "Installed on this PC. DiskTree isn't connected yet."
                      : isTauri ? "Claude Desktop isn't installed on this PC." : "Set up from the DiskTree app."}
                  </div>
                </div>
                {info?.claude_desktop && (
                  info.claude_desktop.connected
                    ? <button className="btn" disabled={busy} onClick={() => toggleClaude(false)}>Remove from Claude Desktop</button>
                    : <button className="btn primary" disabled={busy} onClick={() => toggleClaude(true)}>Add DiskTree to Claude Desktop</button>
                )}
              </div>
              {info?.claude_desktop && (
                <p className="muted connect-note">
                  This adds DiskTree to <span className="mono selectable">{info.claude_desktop.config}</span> and keeps a backup of the file first.
                  {restart && <b> Restart Claude Desktop to load the change.</b>}
                </p>
              )}
            </section>

            <section className="glass card connect-card">
              <div className="card-head">
                <div>
                  <h2 className="card-title">Claude Code</h2>
                  <div className="card-sub">Run this once in a terminal. Or install the DiskTree plugin, which also teaches Claude to check what breaks and never delete files itself.</div>
                </div>
              </div>
              <CopyBlock text={claudeCode} />
              <div style={{ marginTop: 10 }}><CopyBlock text={PLUGIN} /></div>
            </section>

            <section className="glass card connect-card">
              <div className="card-head">
                <div>
                  <h2 className="card-title">Any other AI app</h2>
                  <div className="card-sub">Apps that can run local MCP servers (also called connectors or tools) take this. The exact place to put it depends on the app.</div>
                </div>
              </div>
              <CopyBlock text={json} />
            </section>

            <div className="connect-grid">
              <section className="glass card">
                <div className="card-head">
                  <div>
                    <h2 className="card-title"><IconSpark className="connect-ico" /> What your AI can do</h2>
                    <div className="card-sub">It answers from DiskTree's own numbers, the same ones you see here.</div>
                  </div>
                </div>
                <ul className="connect-list">
                  {CAN_DO.map(([verb, rest]) => <li key={verb}><b>{verb}</b> {rest}</li>)}
                </ul>
              </section>
              <section className="glass card">
                <div className="card-head">
                  <div>
                    <h2 className="card-title"><IconShield className="connect-ico" /> What it can't do</h2>
                    <div className="card-sub">The connector only reads.</div>
                  </div>
                </div>
                <ul className="connect-list">
                  <Li>It can't remove, move or change any file. You do that here, where DiskTree shows what breaks and asks you first.</Li>
                  <Li>It never sees what's inside your files.</Li>
                  <Li>It does see folder and file names, sizes, dates and DiskTree's labels. Those go to the AI app you connect, and from there to its provider, under that app's privacy terms.</Li>
                  <Li>It works only while that AI app runs it. Remove it any time, here or in the app.</Li>
                </ul>
              </section>
            </div>
          </>
        )}
      </div>
    </>
  );
}

function Li({ children }: { children: ReactNode }) {
  return <li>{children}</li>;
}

function CopyBlock({ text }: { text: string }) {
  const { notify } = useApp();
  const copy = async () => {
    try { await navigator.clipboard.writeText(text); notify("Copied."); }
    catch { notify("Couldn't copy. Select the text and copy it instead.", true); }
  };
  return (
    <div className="copy-block">
      <pre className="mono selectable">{text}</pre>
      <button className="btn small" onClick={copy} aria-label="Copy"><IconCopy /> Copy</button>
    </div>
  );
}
