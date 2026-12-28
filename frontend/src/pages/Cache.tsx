import { ArrowDown, ArrowUp, Plus, Trash2 } from "lucide-react";
import { type FormEvent, useState } from "react";
import { DataTable } from "@/components/DataTable";
import { Empty, PageHeader, Panel, QueryView, Skeleton } from "@/components/layout";
import { SaveBar } from "@/components/SaveBar";
import { Button } from "@/components/ui/button";
import { ConfirmDialog } from "@/components/ui/dialog";
import { Checkbox, Field, Input, Select, Toggle } from "@/components/ui/field";
import { useAuth } from "@/context/auth";
import { change, useCacheConfig, useCacheStats, useChange, useEdges, usePages } from "@/hooks/queries";
import { useDraft } from "@/hooks/useDraft";
import type { CacheConfig, CacheObject, CachePolicy, CacheStats, Purge } from "@/types/api";
import { ago, bytes, compact, share } from "@/utils/format";

export default function Cache() {
  const { can } = useAuth();
  return (
    <>
      <PageHeader title="Cache" description="Copies of your files, kept by the edges close to the visitors." />
      <div className="grid gap-5">
        <Usage />
        {can("cache.purge") && <PurgePanel />}
        <Objects />
        <History />
        {can("config.read") && <SettingsPanels />}
      </div>
    </>
  );
}

function Usage() {
  const stats = useCacheStats();
  return (
    <Panel title="Usage" description="Since the edges were started.">
      <QueryView query={stats}>
        {({ total, edges }) => (
          <div className="grid gap-6 xl:grid-cols-[minmax(0,1fr)_minmax(0,2fr)]">
            <dl className="grid grid-cols-2 content-start gap-4">
              {[
                ["Files", compact(total.objects)],
                ["Served from cache", share(total.hit_ratio)],
                ["Hits", compact(total.hits + total.stale)],
                ["Misses", compact(total.misses + total.revalidated)],
              ].map(([label, value]) => (
                <div key={label}>
                  <dt className="text-sm text-muted">{label}</dt>
                  <dd className="figure text-2xl font-semibold">{value}</dd>
                </div>
              ))}
            </dl>
            <ul className="grid content-start gap-5">
              {edges.map(({ name, stats: own }) => (
                <li key={name}>
                  <h3 className="mb-2 font-semibold">{name}</h3>
                  {own ? <Meters stats={own} /> : <p className="text-sm text-muted">Cannot be reached.</p>}
                </li>
              ))}
            </ul>
          </div>
        )}
      </QueryView>
    </Panel>
  );
}

const Meters = ({ stats }: { stats: CacheStats }) => (
  <div className="grid gap-4 sm:grid-cols-2">
    {(
      [
        ["Memory", stats.memory_bytes, stats.memory_limit_bytes],
        ["Disk", stats.disk_bytes, stats.disk_limit_bytes],
      ] as const
    ).map(([label, used, limit]) => (
      <div key={label}>
        <div className="mb-1 flex justify-between gap-3 text-sm">
          <span>{label}</span>
          <span className="figure text-muted">{bytes(used)} used, {bytes(Math.max(limit - used, 0))} free</span>
        </div>
        <div role="meter" aria-label={label} aria-valuemin={0} aria-valuemax={limit} aria-valuenow={used} className="h-2.5 rounded-r bg-raised">
          <div className="h-full min-w-0.5 rounded-r bg-(--series-1)" style={{ width: `${limit ? Math.min((used / limit) * 100, 100) : 0}%` }} />
        </div>
      </div>
    ))}
  </div>
);

type Order = { kind: "url" | "path"; target: string } | { kind: "all" };

function PurgePanel() {
  const [kind, setKind] = useState<Order["kind"]>("url");
  const [order, setOrder] = useState<Order>();
  const [problem, setProblem] = useState<string>();
  const [text, setText] = useState("");
  const purge = useChange(
    (what: Order) => change<Purge>("POST", `/cache/purge/${what.kind}`, what.kind === "all" ? { confirm: true } : { [what.kind]: what.target }),
    { outdated: ["/cache/purges", "/cache/objects", "/cache/stats"], done: "Clearing the cache. The list below shows which edges are done." },
  );
  const submit = (event: FormEvent) => {
    event.preventDefault();
    const target = text.trim();
    if (kind === "url" && !/^https?:\/\/[^/]+/.test(target)) setProblem("Enter a complete address such as https://example.com/style.css");
    else if (kind === "path" && !target.startsWith("/")) setProblem("A path begins with /, such as /images/");
    else {
      setProblem(undefined);
      setOrder(kind === "all" ? { kind } : { kind, target });
    }
  };
  const effects = {
    url: "Edges fetch this address from the origin the next time somebody asks for it.",
    path: "Everything whose path begins like this is fetched from the origin again, for all domains.",
    all: "Every file has to be fetched from the origin again. Until then answers are slower and the origin gets far more requests than usual.",
  };
  return (
    <Panel title="Clear the cache" description="After you have changed files at the origin.">
      <form className="flex flex-wrap items-start gap-3" onSubmit={submit}>
        <Field label="What">
          <Select className="w-56" value={kind} onChange={(event) => { setKind(event.target.value as Order["kind"]); setProblem(undefined); }}>
            <option value="url">One address</option>
            <option value="path">Everything below a path</option>
            <option value="all">Everything</option>
          </Select>
        </Field>
        {kind !== "all" && (
          <Field label={kind === "url" ? "Address" : "Path"} error={problem} className="min-w-64 flex-1">
            <Input value={text} onChange={(event) => setText(event.target.value)} placeholder={kind === "url" ? "https://example.com/style.css" : "/images/"} />
          </Field>
        )}
        <Button type="submit" variant="outline" className="mt-[1.625rem]">Clear…</Button>
      </form>
      {order && (
        <ConfirmDialog
          open
          onClose={() => setOrder(undefined)}
          title={order.kind === "all" ? "Clear the whole cache?" : `Clear ${order.target}?`}
          effect={effects[order.kind]}
          action="Clear cache"
          typed={order.kind === "all" ? "everything" : undefined}
          onConfirm={() => purge.mutateAsync(order)}
        />
      )}
    </Panel>
  );
}

function Objects() {
  const edges = useEdges();
  const [chosen, setChosen] = useState("");
  const [text, setText] = useState("");
  const [prefix, setPrefix] = useState("");
  const edge = chosen || String(edges.data?.[0]?.id ?? "");
  const objects = usePages<CacheObject>("/cache/objects", { edge_id: edge, prefix }, { enabled: edge !== "" });
  return (
    <Panel title="Cached files" flush>
      <form className="flex flex-wrap items-end gap-3 px-5 pb-4" onSubmit={(event) => { event.preventDefault(); setPrefix(text.trim()); void objects.refetch(); }}>
        <Field label="Edge"><Select className="w-44" value={edge} onChange={(event) => setChosen(event.target.value)}>{edges.data?.map(({ id, name }) => <option key={id} value={id}>{name}</option>)}</Select></Field>
        <Field label="Address begins with" className="min-w-56 flex-1"><Input type="search" value={text} placeholder="example.com/images/" onChange={(event) => setText(event.target.value)} /></Field>
        <Button type="submit" variant="outline">Search</Button>
      </form>
      {edges.data?.length === 0 ? (
        <Empty>There is no edge yet.</Empty>
      ) : (
        <QueryView query={objects} skeleton={<Skeleton className="m-5" />} isEmpty={(list) => list.length === 0} empty={prefix ? "No cached file begins like this." : "Nothing is cached yet. Files appear here after the first visitor has asked for them."}>
          {(list) => (
            <DataTable
              label="Cached files"
              rows={list}
              rowKey={(object) => object.url}
              more={objects.hasNextPage ? { load: () => void objects.fetchNextPage(), busy: objects.isFetchingNextPage } : undefined}
              columns={[
                { header: "Address", className: "max-w-md break-all", cell: (object) => object.url },
                { header: "Type", cell: (object) => object.content_type || "–" },
                { header: "Status", numeric: true, cell: (object) => object.status },
                { header: "Size", numeric: true, cell: (object) => bytes(object.size_bytes) },
                { header: "Stored", cell: (object) => ago(object.stored_at) },
                { header: "Fresh", cell: (object) => (new Date(object.expires_at).getTime() > Date.now() ? `until ${new Date(object.expires_at).toLocaleTimeString("en-GB")}` : "expired, is checked with the origin when asked for") },
                { header: "Kept in", cell: (object) => (object.in_memory ? "Memory" : "Disk") },
              ]}
            />
          )}
        </QueryView>
      )}
    </Panel>
  );
}

function History() {
  const purges = usePages<Purge>("/cache/purges", { limit: "5" }, { refresh: 5000 });
  return (
    <Panel title="Last clearings" flush>
      <QueryView query={purges} skeleton={<Skeleton className="m-5" />} isEmpty={(list) => list.length === 0} empty="The cache has not been cleared yet.">
        {(list) => (
          <DataTable
            label="Last clearings"
            rows={list}
            rowKey={(purge) => purge.id}
            more={purges.hasNextPage ? { load: () => void purges.fetchNextPage(), busy: purges.isFetchingNextPage } : undefined}
            columns={[
              { header: "When", cell: (purge) => ago(purge.created_at) },
              { header: "What", className: "max-w-md break-all", cell: (purge) => purge.target ?? "Everything" },
              { header: "By", cell: (purge) => purge.requested_by ?? "–" },
              {
                header: "Edges",
                cell: (purge) => {
                  const open = purge.deliveries.filter(({ delivered_at }) => !delivered_at);
                  return open.length === 0 ? "Done on all edges" : `Waiting for ${open.map(({ edge }) => edge).join(", ")}`;
                },
              },
            ]}
          />
        )}
      </QueryView>
    </Panel>
  );
}

const MB = 1024 * 1024;
const toNumber = (value: string) => (value === "" ? null : Number(value));

function SettingsPanels() {
  const { can } = useAuth();
  const config = useCacheConfig();
  const state = useDraft(config.data);
  const { draft, update, problems } = state;
  const readOnly = !can("config.write");
  const save = useChange((input: CacheConfig) => change<CacheConfig>("PUT", "/cache/config", input), {
    outdated: ["/cache", "/config", "/loadbalancer/config"],
    done: "Cache settings are changed",
    silent: true,
  });
  const size = (key: "memory_bytes" | "disk_bytes" | "max_object_bytes", label: string) => (
    <Field label={label} error={problems[key]}>
      <Input type="number" min={0} disabled={readOnly} value={Math.round((draft?.[key] ?? 0) / MB)} onChange={(event) => update({ [key]: Math.round(Number(event.target.value) * MB) })} />
    </Field>
  );
  return (
    <>
      <Panel title="Limits" description="For every edge. If there is no room left, what was used least recently goes first.">
        <QueryView query={{ ...config, data: draft }}>
          {(current) => (
            <div className="grid gap-4 sm:grid-cols-2 xl:grid-cols-4">
              {size("memory_bytes", "Memory (MB)")}
              {size("disk_bytes", "Disk (MB)")}
              {size("max_object_bytes", "Largest file (MB)")}
              <Field label="Default lifetime (seconds)" hint="For files whose origin does not say how long. Empty: not cached" error={problems.default_ttl_seconds}>
                <Input type="number" min={0} disabled={readOnly} value={current.default_ttl_seconds ?? ""} onChange={(event) => update({ default_ttl_seconds: toNumber(event.target.value) })} />
              </Field>
            </div>
          )}
        </QueryView>
      </Panel>
      <Panel
        title="Rules by path"
        description="The first rule that matches counts. New lifetimes apply to files fetched from then on; clear the cache to apply them at once."
        actions={
          !readOnly && draft && (
            <Button variant="outline" size="sm" onClick={() => update({ policies: [...draft.policies, { name: `Rule ${draft.policies.length + 1}`, path_prefix: "/", edge_ttl_seconds: null, browser_ttl_seconds: null, bypass: false, enabled: true }] })}>
              <Plus aria-hidden />
              Add rule
            </Button>
          )
        }
      >
        <QueryView query={{ ...config, data: draft }} isEmpty={({ policies }) => policies.length === 0} empty="No rules: edges do what the origin says.">
          {({ policies }) => (
            <ol className="grid gap-4">
              {policies.map((policy, index) => (
                <Rule key={index} {...{ policy, index, readOnly, problems }} last={index === policies.length - 1} onChange={(part) => update({ policies: policies.map((old, i) => (i === index ? { ...old, ...part } : old)) })} onRemove={() => update({ policies: policies.filter((_, i) => i !== index) })} onMove={(step) => {
                  const next = [...policies];
                  next.splice(index + step, 0, ...next.splice(index, 1));
                  update({ policies: next });
                }} />
              ))}
            </ol>
          )}
        </QueryView>
      </Panel>
      <SaveBar state={state} effect="All edges take over the settings within a second. If a cache becomes smaller, files are dropped at once." onReload={() => config.refetch()} onSave={() => save.mutateAsync(draft!).then(state.succeeded, state.failed)} />
    </>
  );
}

interface RuleProps {
  policy: CachePolicy;
  index: number;
  last: boolean;
  readOnly: boolean;
  problems: Record<string, string>;
  onChange: (part: Partial<CachePolicy>) => void;
  onRemove: () => void;
  onMove: (step: number) => void;
}
function Rule({ policy, index, last, readOnly, problems, onChange, onRemove, onMove }: RuleProps) {
  const problem = (field: string) => problems[`policies[${index}].${field}`];
  return (
    <li className="rounded-md border p-4">
      <fieldset disabled={readOnly} className="grid gap-4 sm:grid-cols-2 xl:grid-cols-4">
        <legend className="sr-only">{policy.name}</legend>
        <Field label="Name" error={problem("name")}><Input value={policy.name} onChange={(event) => onChange({ name: event.target.value })} /></Field>
        <Field label="Path begins with" error={problem("path_prefix")}><Input value={policy.path_prefix} onChange={(event) => onChange({ path_prefix: event.target.value })} /></Field>
        <Field label="Keep on edges (seconds)" hint="Empty: as the origin says" error={problem("edge_ttl_seconds")}><Input type="number" min={0} disabled={policy.bypass} value={policy.edge_ttl_seconds ?? ""} onChange={(event) => onChange({ edge_ttl_seconds: toNumber(event.target.value) })} /></Field>
        <Field label="Keep in browsers (seconds)" hint="Empty: as the origin says" error={problem("browser_ttl_seconds")}><Input type="number" min={0} disabled={policy.bypass} value={policy.browser_ttl_seconds ?? ""} onChange={(event) => onChange({ browser_ttl_seconds: toNumber(event.target.value) })} /></Field>
      </fieldset>
      <div className="mt-4 flex flex-wrap items-center justify-between gap-3">
        <div className="flex flex-wrap items-center gap-6">
          <Toggle label="In use" checked={policy.enabled} disabled={readOnly} onChange={(enabled) => onChange({ enabled })} />
          <Checkbox label="Never cache" checked={policy.bypass} disabled={readOnly} onChange={(bypass) => onChange({ bypass })} />
        </div>
        {!readOnly && (
          <div className="flex gap-1">
            <Button variant="ghost" size="icon" aria-label={`Move ${policy.name} up`} disabled={index === 0} onClick={() => onMove(-1)}><ArrowUp /></Button>
            <Button variant="ghost" size="icon" aria-label={`Move ${policy.name} down`} disabled={last} onClick={() => onMove(1)}><ArrowDown /></Button>
            <Button variant="ghost" size="icon" aria-label={`Remove ${policy.name}`} onClick={onRemove}><Trash2 /></Button>
          </div>
        )}
      </div>
    </li>
  );
}
