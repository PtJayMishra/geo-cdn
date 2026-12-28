/** What is shown where there is no value. Never zero: that would be a measurement. */
export const NONE = "–";

type Value = number | null | undefined;

const whole = new Intl.NumberFormat("en");
const short = new Intl.NumberFormat("en", { notation: "compact", maximumFractionDigits: 1 });

export const count = (value: Value) => (value == null ? NONE : whole.format(value));
export const compact = (value: Value) =>
  value == null ? NONE : value < 10_000 ? whole.format(Math.round(value)) : short.format(value);

export function bytes(value: Value): string {
  if (value == null) return NONE;
  const units = ["B", "KB", "MB", "GB", "TB", "PB"];
  let unit = 0;
  while (value >= 1024 && unit < units.length - 1) {
    value /= 1024;
    unit++;
  }
  return `${value.toFixed(unit === 0 || value >= 100 ? 0 : 1)} ${units[unit]}`;
}

/** 0.123 as 12%. A few errors among many requests must not look like none. */
export function share(value: Value): string {
  if (value == null) return NONE;
  if (value > 0 && value < 0.001) return "<0.1%";
  if (value > 0.999 && value < 1) return ">99.9%";
  return `${(value * 100).toFixed((value > 0 && value < 0.1) || (value > 0.99 && value < 1) ? 1 : 0)}%`;
}
export const percent = (value: Value) => (value == null ? NONE : `${value.toFixed(value < 10 ? 1 : 0)}%`);
export const milliseconds = (value: Value) =>
  value == null ? NONE : value >= 1000 ? `${(value / 1000).toFixed(1)} s` : `${value.toFixed(value < 10 ? 1 : 0)} ms`;
export const perSecond = (value: Value) => (value == null ? NONE : `${value > 0 && value < 10 ? value.toFixed(1) : compact(value)}/s`);

export function duration(seconds: Value): string {
  if (seconds == null) return NONE;
  if (seconds < 60) return `${Math.round(seconds)} s`;
  if (seconds < 3600) return `${Math.round(seconds / 60)} min`;
  if (seconds < 172_800) return `${Math.round(seconds / 3600)} h`;
  return `${Math.round(seconds / 86_400)} days`;
}

export const dateTime = (value: string | null | undefined) =>
  value ? new Date(value).toLocaleString("en-GB", { dateStyle: "medium", timeStyle: "medium" }) : NONE;
export const time = (value: string) =>
  new Date(value).toLocaleTimeString("en-GB", { hour: "2-digit", minute: "2-digit", second: "2-digit" });

export function ago(value: string | null | undefined, now = Date.now()): string {
  if (!value) return "never";
  const seconds = Math.max(0, (now - new Date(value).getTime()) / 1000);
  return seconds < 10 ? "just now" : `${duration(seconds)} ago`;
}
export const bytesPerSecond = (value: Value) => (value == null ? NONE : `${bytes(value)}/s`);
