import type { ReactNode } from "react";
import { CountUp } from "./common";

export type Tone = "" | "warn" | "bad";

/** How worried to look about a drive this full. */
export function fullTone(frac: number): Tone {
  return frac >= 0.9 ? "bad" : frac >= 0.75 ? "warn" : "";
}

/** The same thing in words. */
export function fullWords(frac: number): string {
  return frac >= 0.9 ? "Almost full" : frac >= 0.75 ? "Getting full" : "Plenty of room";
}

/** A number with its unit set smaller: "43.5 GB". The text stays the same for readers and copy. */
export function Figure({ text }: { text: string }) {
  const m = /^(.*\d)(\s?)([A-Za-z%]+)$/.exec(text);
  if (!m) return <CountUp text={text} />;
  return <><CountUp text={m[1]} />{m[2]}<span className="unit">{m[3]}</span></>;
}

export interface Slice { label: string; value: number; color: string }

/** A ring split into parts, with whatever matters most written in the middle. */
export function Donut({ slices, size = 168, label, children }: { slices: Slice[]; size?: number; label: string; children?: ReactNode }) {
  const total = slices.reduce((s, x) => s + x.value, 0) || 1;
  const gap = slices.filter((s) => s.value > 0).length > 1 ? 0.006 : 0;
  let at = 0;
  return (
    <div className="donut" style={{ width: size, height: size }} role="img" aria-label={label}>
      <svg viewBox="0 0 100 100" aria-hidden>
        {slices.map((s) => {
          const f = s.value / total;
          const from = at;
          at += f;
          if (f <= 0) return null;
          return <circle key={s.label} cx={50} cy={50} r={42} pathLength={1} style={{ stroke: s.color }}
            strokeDasharray={`${Math.max(0.004, f - gap)} 1`} strokeDashoffset={-from} transform="rotate(-90 50 50)" />;
        })}
      </svg>
      <div className="donut-face">{children}</div>
    </div>
  );
}
