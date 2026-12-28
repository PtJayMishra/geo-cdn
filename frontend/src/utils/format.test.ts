import { expect, test } from "vitest";
import { ago, bytes, compact, duration, milliseconds, NONE, perSecond, share } from "@/utils/format";

test("missing values are never shown as zero", () => {
  for (const format of [ago, bytes, compact, duration, milliseconds, perSecond, share]) {
    expect(["never", NONE]).toContain(format(null as never));
  }
});

test("figures are short and have a unit", () => {
  expect(bytes(0)).toBe("0 B");
  expect(bytes(1536)).toBe("1.5 KB");
  expect(bytes(5 * 1024 ** 3)).toBe("5.0 GB");
  expect(share(0.004)).toBe("0.4%");
  expect(share(1)).toBe("100%");
  expect(share(0.00001)).toBe("<0.1%");
  expect(share(0.99999)).toBe(">99.9%");
  expect(perSecond(0)).toBe("0/s");
  expect(perSecond(0.24)).toBe("0.2/s");
  expect(milliseconds(1500)).toBe("1.5 s");
  expect(compact(1_250_000)).toBe("1.3M");
  expect(duration(7200)).toBe("2 h");
  expect(ago("2026-01-01T00:00:00Z", Date.UTC(2026, 0, 1, 0, 5))).toBe("5 min ago");
});
