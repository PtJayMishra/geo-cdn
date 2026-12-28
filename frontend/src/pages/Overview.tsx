import { Link } from "react-router";
import { CACHE_LINES, SENT_LINE, STATUS_LINES } from "@/components/charts";
import { DataTable } from "@/components/DataTable";
import { DeliveryPath } from "@/components/DeliveryPath";
import { PageHeader, Panel, QueryView, Skeleton } from "@/components/layout";
import { PeriodPicker } from "@/components/PeriodPicker";
import { TimeChart } from "@/components/TimeChart";
import { useAuth } from "@/context/auth";
import { useEdges, useOverview, useSeries } from "@/hooks/queries";
import { usePeriod } from "@/hooks/usePeriod";
import type { Edge, Overview as Figures } from "@/types/api";
import { bytes, bytesPerSecond, compact, milliseconds, percent, perSecond, share } from "@/utils/format";

export default function Overview() {
  const { can } = useAuth();
  const state = usePeriod();
  const overview = useOverview(state.period);
  const edges = useEdges();
  const traffic = useSeries("/dashboard/traffic", state.period);
  const cache = useSeries("/dashboard/cache", state.period);
  const bandwidth = useSeries("/dashboard/bandwidth", state.period);
  return (
    <>
      <PageHeader title="Overview">
        <PeriodPicker state={state} />
      </PageHeader>
      <Panel title="How requests travel now" description="The thicker the line, the more requests take this way." className="mb-5">
        <QueryView
          query={edges}
          isEmpty={(list) => list.length === 0}
          empty={<>No edge yet. <Link className="text-action underline" to="/edges">Add the first one</Link>.</>}
          skeleton={<Skeleton className="h-52" />}
        >
          {(list) => <DeliveryPath edges={list} origins={overview.data?.origins ?? []} />}
        </QueryView>
      </Panel>
      <Panel className="mb-5">
        <QueryView query={overview} skeleton={<Skeleton className="h-20" />}>
          {(figures) => <KeyFigures figures={figures} />}
        </QueryView>
      </Panel>
      <div className="grid gap-5 xl:grid-cols-2">
        <TimeChart title="Requests" query={traffic} lines={STATUS_LINES} format={perSecond} total={compact} stacked rate />
        <TimeChart title="Where answers came from" query={cache} lines={CACHE_LINES} format={perSecond} total={compact} stacked rate />
        <TimeChart title="Bandwidth" query={bandwidth} lines={SENT_LINE} format={bytesPerSecond} total={bytes} rate />
        {can("nodes.read") && (
          <Panel title="Edges now" flush>
            <QueryView query={edges} skeleton={<Skeleton className="m-5" />}>
              {(list) => <EdgeTable edges={list} />}
            </QueryView>
          </Panel>
        )}
      </div>
    </>
  );
}

function KeyFigures({ figures }: { figures: Figures }) {
  const items = [
    { label: "Requests", value: compact(figures.requests) },
    { label: "Sent", value: bytes(figures.sent_bytes) },
    { label: "Served from cache", value: share(figures.hit_ratio), note: `${share(figures.miss_ratio)} needed the origin` },
    { label: "Average response", value: milliseconds(figures.latency_average_ms) },
    { label: "Server errors", value: share(figures.error_ratio) },
    { label: "Edges in service", value: `${figures.edges_online} of ${figures.edges_total}` },
  ];
  return (
    <dl className="grid grid-cols-2 gap-x-6 gap-y-5 md:grid-cols-3 2xl:grid-cols-6">
      {items.map(({ label, value, note }) => (
        <div key={label}>
          <dt className="text-sm text-muted">{label}</dt>
          <dd className="figure text-2xl font-semibold">{value}</dd>
          {note && <dd className="text-sm text-muted">{note}</dd>}
        </div>
      ))}
    </dl>
  );
}

const EdgeTable = ({ edges }: { edges: Edge[] }) => (
  <DataTable
    label="Edges now"
    rows={edges}
    rowKey={(edge) => edge.id}
    columns={[
      { header: "Edge", cell: (edge) => <Link className="font-medium whitespace-nowrap text-action hover:underline" to={`/edges/${edge.id}`}>{edge.name}</Link> },
      { header: "Requests", numeric: true, cell: (edge) => perSecond(edge.current?.requests_per_second) },
      { header: "Response, 95%", numeric: true, cell: (edge) => milliseconds(edge.current?.latency_p95_ms) },
      { header: "From cache", numeric: true, cell: (edge) => share(edge.current?.hit_ratio) },
      { header: "CPU", numeric: true, cell: (edge) => percent(edge.current?.cpu_percent) },
      { header: "Memory", numeric: true, cell: (edge) => bytes(edge.current?.memory_bytes) },
    ]}
  />
);
