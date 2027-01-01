import { describe, expect, it } from "vitest";
import { fillWords } from "./Widget";

const f = (bytes_per_day: number, days_left: number, enough_data = true) =>
  fillWords({ forecast: { enough_data, bytes_per_day, days_left, full_at: 0, fit: 1, samples: 9, span_days: 9 } });

describe("filling-up widget", () => {
  it("says when a drive will be full in plain words", () => {
    expect(f(1e9, 1)).toBe("Full in about 1 day");
    expect(f(1e9, 12.4)).toBe("Full in about 12 days");
    expect(f(1e8, 180)).toBe("Full in about 6 months");
    expect(f(1e6, 5000)).toBe("Room for years at this rate");
  });
  it("doesn't guess without enough history, or when space isn't shrinking", () => {
    expect(f(1e9, 3, false)).toContain("Still learning");
    expect(f(-1e6, -1)).toBe("Not filling up");
    expect(f(0, -1)).toBe("Not filling up");
  });
});
