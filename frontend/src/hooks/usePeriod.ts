import { useEffect, useMemo, useState } from "react";
import { useSearchParams } from "react-router";

export const PRESETS = [
  { key: "15m", label: "15 minutes", seconds: 900 },
  { key: "1h", label: "1 hour", seconds: 3600 },
  { key: "24h", label: "24 hours", seconds: 86_400 },
  { key: "7d", label: "7 days", seconds: 604_800 },
] as const;

/** The period in the address of the page, so that it survives a reload and can be shared. */
export function usePeriod() {
  const [params, setParams] = useSearchParams();
  const from = params.get("from") ?? undefined;
  const to = params.get("to") ?? undefined;
  const custom = Boolean(from && to);
  const preset = PRESETS.find((p) => p.key === params.get("period")) ?? PRESETS[1];

  // A preset ends now, so it moves along.
  const step = preset.seconds > 3600 ? 60_000 : 10_000;
  const [now, setNow] = useState(() => Date.now());
  useEffect(() => {
    if (custom) return;
    setNow(Date.now());
    const timer = setInterval(() => setNow(Date.now()), step);
    return () => clearInterval(timer);
  }, [custom, step]);

  const period = useMemo(
    () =>
      custom
        ? { from, to }
        : { from: new Date(now - preset.seconds * 1000).toISOString(), to: new Date(now).toISOString() },
    [custom, from, to, now, preset],
  );
  const change = (values: Record<string, string>) =>
    setParams((old) => {
      const next = new URLSearchParams(old);
      for (const key of ["period", "from", "to"]) next.delete(key);
      for (const [key, value] of Object.entries(values)) next.set(key, value);
      return next;
    });
  return {
    period,
    selected: custom ? "custom" : preset.key,
    choosePreset: (key: string) => change({ period: key }),
    chooseCustom: (start: string, end: string) => change({ from: start, to: end }),
  };
}
