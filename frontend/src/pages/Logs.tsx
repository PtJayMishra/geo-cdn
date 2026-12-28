import { type FormEvent, useState } from "react";
import { useSearchParams } from "react-router";
import { type Column, DataTable } from "@/components/DataTable";
import { PageHeader, Panel, QueryView, Skeleton } from "@/components/layout";
import { PeriodPicker } from "@/components/PeriodPicker";
import { Button } from "@/components/ui/button";
import { Field, Input, Select } from "@/components/ui/field";
import { usePages, useSystemStatus } from "@/hooks/queries";
import { usePeriod } from "@/hooks/usePeriod";
import type { AccessLog, ErrorLog } from "@/types/api";
import { cn } from "@/utils/cn";
import { bytes, dateTime, milliseconds } from "@/utils/format";

const KINDS = [
  { key: "access", label: "Requests", text: "Every request, as the router and the edges have seen it." },
  { key: "errors", label: "All messages", text: "What the servers had to say, most of all about problems." },
  { key: "origin", label: "Origin", text: "Problems with fetching files from the origins." },
  { key: "cache", label: "Cache", text: "Messages of the caches." },
  { key: "edges", label: "Edges", text: "Edges that failed or came back, as the router has seen it." },
] as const;
const FILTERS = ["search", "node", "status", "cache_result", "level"] as const;

export default function Logs() {
  const state = usePeriod();
  const [params, setParams] = useSearchParams();
  const kind = KINDS.find(({ key }) => key === params.get("kind")) ?? KINDS[0];
  // The period of the last search: a list that moves on by itself cannot be read.
  const [period, setPeriod] = useState(state.period);
  const [search, setSearch] = useState(params.get("search") ?? "");
  const nodes = useSystemStatus();
  const set = (values: Record<string, string>) => {
    setPeriod(state.period);
    setParams((old) => {
      const next = new URLSearchParams(old);
      for (const [key, value] of Object.entries(values)) value ? next.set(key, value) : next.delete(key);
      return next;
    });
  };
  const chosen = state.selected === "custom" ? state.period : period;
  const filter = {
    ...chosen,
    ...Object.fromEntries(FILTERS.filter((key) => (key === "status" || key === "cache_result" ? kind.key === "access" : key !== "level" || kind.key !== "access")).map((key) => [key, params.get(key) ?? undefined])),
  };
  const submit = (event: FormEvent) => {
    event.preventDefault();
    set({ search: search.trim() });
  };
  const select = (key: string, label: string, options: [string, string][]) => (
    <Field label={label}>
      <Select className="w-44" value={params.get(key) ?? ""} onChange={(event) => set({ [key]: event.target.value })}>
        {options.map(([value, text]) => <option key={value} value={value}>{text}</option>)}
      </Select>
    </Field>
  );
  return (
    <>
      <PageHeader title="Logs" description={kind.text}>
        <PeriodPicker state={{ ...state, choosePreset: (key) => { state.choosePreset(key); setPeriod(state.period); } }} />
      </PageHeader>
      <div role="group" aria-label="Kind of log" className="mb-4 flex flex-wrap gap-1 border-b">
        {KINDS.map(({ key, label }) => (
          <button key={key} type="button" aria-pressed={kind.key === key} onClick={() => set({ kind: key === "access" ? "" : key })} className={cn("-mb-px border-b-2 px-3 py-2 text-sm", kind.key === key ? "border-action font-semibold" : "border-transparent text-muted hover:text-ink")}>
            {label}
          </button>
        ))}
      </div>
      <form className="mb-4 flex flex-wrap items-end gap-3" onSubmit={submit}>
        <Field label={kind.key === "access" ? "Address contains" : "Message contains"} className="min-w-56 flex-1"><Input type="search" value={search} onChange={(event) => setSearch(event.target.value)} /></Field>
        {select("node", "Server", [["", "All"], ...(nodes.data ?? []).filter(({ kind: type }) => type === "router" || type === "edge").map(({ name }): [string, string] => [name, name])])}
        {kind.key === "access" ? (
          <>
            {select("status", "Status", [["", "All"], ["2xx", "2xx success"], ["3xx", "3xx redirect"], ["4xx", "4xx refused"], ["5xx", "5xx server error"], ["404", "404 not found"], ["429", "429 too many"]])}
            {select("cache_result", "Cache", [["", "All"], ["HIT", "Hit"], ["MISS", "Miss"], ["REVALIDATED", "Confirmed"], ["STALE", "Expired copy"], ["BYPASS", "Never cached"]])}
          </>
        ) : (
          select("level", "Level", [["", "All"], ["warning", "Warnings and worse"], ["error", "Errors and worse"], ["critical", "Critical"]])
        )}
        <Button type="submit">Search</Button>
      </form>
      <Panel flush className="pt-1">
        {kind.key === "access" ? <Entries<AccessLog> url="/logs/access" filter={filter} columns={ACCESS} /> : <Entries<ErrorLog> url={`/logs/${kind.key}`} filter={filter} columns={MESSAGES} />}
      </Panel>
    </>
  );
}

const ACCESS: Column<AccessLog>[] = [
  { header: "Time", className: "whitespace-nowrap", cell: (entry) => dateTime(entry.at) },
  { header: "Server", cell: (entry) => entry.node },
  { header: "Visitor", cell: (entry) => entry.client ?? "–" },
  { header: "Request", className: "max-w-md break-all", cell: (entry) => <><span className="text-muted">{entry.method}</span> {entry.url}</> },
  { header: "Status", numeric: true, cell: (entry) => <span className={cn(entry.status >= 500 ? "font-semibold text-critical" : entry.status >= 400 && "text-warning")}>{entry.status}</span> },
  { header: "Cache", cell: (entry) => entry.cache_result ?? "–" },
  { header: "Time taken", numeric: true, cell: (entry) => milliseconds(entry.duration_ms) },
  { header: "Size", numeric: true, cell: (entry) => bytes(entry.sent_bytes) },
];
const MESSAGES: Column<ErrorLog>[] = [
  { header: "Time", className: "whitespace-nowrap", cell: (entry) => dateTime(entry.at) },
  { header: "Server", cell: (entry) => entry.node },
  { header: "Level", cell: (entry) => <span className={cn("capitalize", entry.level === "warning" && "text-warning", (entry.level === "error" || entry.level === "critical") && "font-semibold text-critical")}>{entry.level}</span> },
  { header: "About", cell: (entry) => <span className="capitalize">{entry.category}</span> },
  { header: "Message", className: "max-w-2xl break-words", cell: (entry) => entry.message },
];

function Entries<T extends { at: string; node: string }>({ url, filter, columns }: { url: string; filter: Record<string, string | undefined>; columns: Column<T>[] }) {
  const entries = usePages<T>(url, filter);
  return (
    <QueryView query={entries} skeleton={<Skeleton className="m-5 h-72" />} isEmpty={(list) => list.length === 0} empty="No entry matches. Try a longer period or fewer filters.">
      {(list) => <DataTable label="Log entries" rows={list} rowKey={(entry, index) => `${entry.at}${entry.node}${index}`} columns={columns} more={entries.hasNextPage ? { load: () => void entries.fetchNextPage(), busy: entries.isFetchingNextPage } : undefined} />}
    </QueryView>
  );
}
