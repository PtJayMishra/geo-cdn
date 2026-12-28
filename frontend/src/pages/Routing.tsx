import { Bars } from "@/pages/Analytics";
import { EventList } from "@/components/EventList";
import { PageHeader, Panel, QueryView, Skeleton } from "@/components/layout";
import { PeriodPicker } from "@/components/PeriodPicker";
import { SaveBar } from "@/components/SaveBar";
import { Button } from "@/components/ui/button";
import { Field, Input, Toggle } from "@/components/ui/field";
import { useAuth } from "@/context/auth";
import { change, useChange, useDistribution, useEdges, useLoadBalancerConfig, usePages } from "@/hooks/queries";
import { useDraft } from "@/hooks/useDraft";
import { usePeriod } from "@/hooks/usePeriod";
import type { LoadBalancerConfig, NodeEvent } from "@/types/api";
import { cn } from "@/utils/cn";
import { compact, share } from "@/utils/format";

const ALGORITHMS: { value: LoadBalancerConfig["algorithm"]; label: string; text: string }[] = [
  { value: "round_robin", label: "Round robin", text: "Edges take turns. Good if they are equally strong." },
  { value: "least_connections", label: "Least connections", text: "The edge with the fewest requests in progress. Good if some answers take much longer than others." },
  { value: "weighted", label: "Weighted", text: "Each edge gets a share that you choose. Good if edges differ in strength." },
];

export default function Routing() {
  const { can } = useAuth();
  const period = usePeriod();
  const config = useLoadBalancerConfig();
  const edges = useEdges();
  const distribution = useDistribution(period.period, "/loadbalancer/stats");
  const events = usePages<NodeEvent>("/loadbalancer/events", { limit: "20" }, { refresh: 10_000, enabled: can("nodes.read") });
  const state = useDraft(config.data);
  const { draft, update } = state;
  const readOnly = !can("config.write");
  const save = useChange((input: LoadBalancerConfig) => change<LoadBalancerConfig>("PUT", "/loadbalancer/config", input), {
    outdated: ["/loadbalancer", "/config", "/cache/config", "/edges"],
    done: "Routing is changed",
    silent: true,
  });
  const nameOf = (id: number) => edges.data?.find((edge) => edge.id === id)?.name ?? `Edge ${id}`;
  const totalWeight = draft?.weights.reduce((sum, { weight }) => sum + (weight || 0), 0) ?? 0;
  const number = (value: string) => (value === "" ? 0 : Number(value));

  return (
    <>
      <PageHeader title="Load balancer" description="How the router shares requests among the edges.">
        <PeriodPicker state={period} />
      </PageHeader>
      <div className="grid items-start gap-5 xl:grid-cols-2">
        <Panel title="Algorithm">
          <QueryView query={{ ...config, data: draft }} skeleton={<Skeleton className="h-56" />}>
            {(current) => (
              <fieldset disabled={readOnly} className="grid gap-2">
                <legend className="sr-only">Algorithm</legend>
                {ALGORITHMS.map(({ value, label, text }) => (
                  <label key={value} className={cn("flex cursor-pointer gap-3 rounded-md border p-3 has-focus-visible:outline-2 has-focus-visible:outline-action", current.algorithm === value && "border-action bg-raised")}>
                    <input type="radio" name="algorithm" className="mt-1 size-4 shrink-0 accent-(--action)" checked={current.algorithm === value} onChange={() => update({ algorithm: value })} />
                    <span>
                      <span className="block font-medium">{label}</span>
                      <span className="text-sm text-muted">{text}</span>
                    </span>
                  </label>
                ))}
                {current.algorithm === "weighted" && (
                  <div className="mt-3 grid gap-3">
                    {current.weights.map(({ edge_id, weight }) => (
                      <div key={edge_id} className="flex items-end justify-between gap-4">
                        <Field label={`Weight of ${nameOf(edge_id)}`} className="w-40">
                          <Input type="number" min={1} max={100} value={weight || ""} onChange={(event) => update({ weights: current.weights.map((item) => (item.edge_id === edge_id ? { edge_id, weight: number(event.target.value) } : item)) })} />
                        </Field>
                        <span className="figure pb-2 text-sm text-muted">{share(totalWeight ? weight / totalWeight : null)} of requests</span>
                      </div>
                    ))}
                  </div>
                )}
              </fieldset>
            )}
          </QueryView>
        </Panel>

        <Panel title="Health check" description="The router asks every edge regularly whether it is well.">
          <QueryView query={{ ...config, data: draft }} skeleton={<Skeleton className="h-56" />}>
            {({ health_check: check }) => {
              const set = (part: Partial<typeof check>) => update({ health_check: { ...check, ...part } });
              const field = (key: "interval_ms" | "timeout_ms" | "unhealthy_after" | "healthy_after", label: string) => (
                <Field label={label} error={state.problems[`health_check.${key}`]}>
                  <Input type="number" value={check[key] || ""} disabled={readOnly} onChange={(event) => set({ [key]: number(event.target.value) })} />
                </Field>
              );
              return (
                <div className="grid gap-4 sm:grid-cols-2">
                  <div className="sm:col-span-2">
                    <Toggle label="Send requests only to healthy edges" hint={check.enabled ? undefined : "Visitors will notice when an edge fails."} checked={check.enabled} disabled={readOnly} onChange={(enabled) => set({ enabled })} />
                  </div>
                  {field("interval_ms", "Ask every (ms)")}
                  {field("timeout_ms", "Wait at most (ms)")}
                  {field("unhealthy_after", "Take out after failures")}
                  {field("healthy_after", "Take back after successes")}
                </div>
              );
            }}
          </QueryView>
        </Panel>

        <Panel title="Distribution" description="What each edge really got.">
          <QueryView query={distribution} isEmpty={(list) => list.every((edge) => edge.requests === 0)} empty="No requests in this period.">
            {(list) => <Bars rows={list.map((edge) => ({ key: edge.edge, label: edge.edge, color: 1, share: edge.share ?? 0, text: `${share(edge.share)}, ${compact(edge.requests)} requests, ${compact(edge.failures)} errors` }))} />}
          </QueryView>
        </Panel>
        <Panel title="Events" description="When edges failed, came back or got new settings.">
          <QueryView query={events} isEmpty={(list) => list.length === 0} empty="Nothing has happened yet.">
            {(list) => (
              <>
                <EventList events={list} />
                {events.hasNextPage && <Button variant="outline" size="sm" className="mt-3" busy={events.isFetchingNextPage} onClick={() => void events.fetchNextPage()}>Load more</Button>}
              </>
            )}
          </QueryView>
        </Panel>
      </div>
      <SaveBar state={state} effect="New requests are shared in the new way at once. Requests in progress are not affected." onReload={() => config.refetch()} onSave={() => save.mutateAsync(draft!).then(state.succeeded, state.failed)} />
    </>
  );
}
