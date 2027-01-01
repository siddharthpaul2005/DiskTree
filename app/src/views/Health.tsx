import { useEffect, useState } from "react";
import { useApp } from "../state";
import type { DiskHealth } from "../lib/types";
import { formatBytes } from "../lib/format";
import { isTauri, widgetAdd } from "../lib/platform";
import { Empty, LoadError, Loading, PageHead } from "../components/common";
import { Donut, Figure } from "../components/Charts";
import { IconDrive } from "../components/Icons";

const VERDICT: Record<DiskHealth["verdict"], { text: string; badge: string }> = {
  good: { text: "Good", badge: "good" },
  watch: { text: "Keep an eye on it", badge: "warn" },
  replace: { text: "Back up now", badge: "bad" },
  unknown: { text: "Unknown", badge: "" },
};

/** Each physical disk's health: Windows' status plus the NVMe health log. Read-only. */
export function HealthView() {
  const { api, notify } = useApp();
  const [disks, setDisks] = useState<DiskHealth[] | null>(null);
  const [error, setError] = useState<string | null>(null);
  const [attempt, setAttempt] = useState(0);

  useEffect(() => {
    let live = true;
    setError(null);
    api.diskHealth().then((d) => live && setDisks(d)).catch((e) => live && setError(e.message));
    return () => { live = false; };
  }, [api, attempt]);

  const addWidget = async () => {
    try { await widgetAdd("health"); notify("Added the disk health widget to your desktop."); }
    catch (e: any) { notify(e.message ?? String(e), true); }
  };

  return (
    <>
      <PageHead
        title="Disk health"
        sub="Is your disk OK? This is what it reports about itself."
        actions={isTauri ? <button className="btn" onClick={addWidget}>Show on desktop</button> : undefined}
      />
      <div className="page">
        {error ? <LoadError message={error} onRetry={() => setAttempt((a) => a + 1)} />
          : !disks ? <Loading />
          : disks.length === 0 ? (
            <section className="glass card"><Empty icon={<IconDrive />} title="No disks reported their health">Windows didn't return any physical disks.</Empty></section>
          ) : disks.map((d) => <DiskCard key={d.number} d={d} />)}
      </div>
    </>
  );
}

function DiskCard({ d }: { d: DiskHealth }) {
  const v = VERDICT[d.verdict];
  const n = d.nvme;
  const life = n ? Math.max(0, 100 - n.life_used_pct) : null;
  return (
    <section className="glass card health-card">
      <div className="card-head">
        <div className="grow">
          <h2 className="card-title">
            {d.drives.length ? d.drives.map((x) => x.replace(/\\$/, "")).join(" ") : `Disk ${d.number}`}
            <span className={"badge " + v.badge} style={{ marginLeft: 10 }}>{v.text}</span>
          </h2>
          <div className="card-sub">{d.model} · {[d.media, d.bus, formatBytes(d.size)].filter(Boolean).join(" · ")}</div>
        </div>
      </div>
      <ul className="health-notes">{d.notes.map((x) => <li key={x}>{x}</li>)}</ul>
      {n && life != null && (
        <>
          <div className="health-reading">
          <Donut size={150} label={`${life}% of rated life left`} slices={[
            { label: "Left", value: life, color: d.verdict === "replace" ? "var(--red)" : d.verdict === "watch" ? "#ff8f47" : "#2fc4b0" },
            { label: "Used", value: 100 - life, color: "var(--free)" },
          ]}>
            <span className="donut-value"><Figure text={`${life}%`} /></span>
            <span className="donut-label">life left</span>
          </Donut>
          <div className="ai-facts health-facts">
            <Fact label="Temperature" value={`${n.temperature_c} °C`} />
            <Fact label="Spare capacity" value={`${n.spare_pct}%`} note={`Warns below ${n.spare_threshold}%`} />
            <Fact label="Written" value={formatBytes(n.bytes_written)} note={`${formatBytes(n.bytes_read)} read`} />
            <Fact label="Powered on" value={`${n.power_on_hours.toLocaleString()} h`} note={`about ${Math.round(n.power_on_hours / 24).toLocaleString()} days`} />
            <Fact label="Data errors" value={n.media_errors.toLocaleString()} bad={n.media_errors > 0} />
            <Fact label="Unexpected power-offs" value={n.unsafe_shutdowns.toLocaleString()} note="Shutdowns without a proper turn-off" />
          </div>
          </div>
        </>
      )}
    </section>
  );
}

function Fact({ label, value, note, bad }: { label: string; value: string; note?: string; bad?: boolean }) {
  return (
    <div className="ai-fact">
      <div className="stat-label">{label}</div>
      <div className={"ai-fact-value num" + (bad ? " warn-text" : "")}>{value}</div>
      {note && <div className="muted">{note}</div>}
    </div>
  );
}
