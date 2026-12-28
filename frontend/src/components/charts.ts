import type { ChartLine } from "@/components/TimeChart";
import type { Series } from "@/types/api";

// Every measure has the same colour on every page.
export const STATUS_LINES: [ChartLine, ChartLine, ChartLine, ChartLine] = [
  { name: "2xx", label: "2xx success", color: 1 },
  { name: "3xx", label: "3xx redirect or unchanged", color: 3 },
  { name: "4xx", label: "4xx not found or refused", color: 4 },
  { name: "5xx", label: "5xx server error", color: 2 },
];
export const CACHE_LINES: ChartLine[] = [
  { name: "hits", label: "From cache", color: 1 },
  { name: "misses", label: "From origin", color: 2 },
  { name: "revalidated", label: "Confirmed by origin", color: 3 },
  { name: "stale", label: "Expired copy", color: 4 },
  { name: "bypassed", label: "Never cached", color: 5 },
];
export const LATENCY_LINES: ChartLine[] = [
  { name: "p50", label: "Median", color: 1 },
  { name: "p95", label: "95%", color: 3 },
  { name: "p99", label: "99%", color: 2 },
];
export const SENT_LINE: ChartLine[] = [{ name: "sent", label: "Sent in total", color: 1 }];

export const totalOf = (series: Series | undefined, name: string) => series?.lines.find((line) => line.name === name)?.total;
