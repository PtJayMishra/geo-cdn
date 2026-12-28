import { useState } from "react";
import { Link, useNavigate, useParams } from "react-router";
import { CACHE_LINES, LATENCY_LINES, SENT_LINE } from "@/components/charts";
import { EventList } from "@/components/EventList";
import { PageHeader, Panel, QueryView, Skeleton } from "@/components/layout";
import { PeriodPicker } from "@/components/PeriodPicker";
import { StateBadge } from "@/components/StateBadge";
import { TimeChart } from "@/components/TimeChart";
import { Dialog } from "@/components/ui/dialog";
import { useAuth } from "@/context/auth";
import { useEdge, useEdgeHealth, useSeries } from "@/hooks/queries";
import { usePeriod } from "@/hooks/usePeriod";
import { EdgeActions, EdgeForm } from "@/pages/Edges";
import type { Edge } from "@/types/api";
import { bytes, bytesPerSecond, compact, duration, milliseconds, percent, perSecond, share } from "@/utils/format";

export default function EdgeDetail() {
  const { id = "" } = useParams();
  const { can } = useAuth();
  const navigate = useNavigate();
  const state = usePeriod();
  const edge = useEdge(id);
  const health = useEdgeHealth(id);
  const metrics = useSeries(`/edges/${id}/metrics`, state.period);
  const [editing, setEditing] = useState(false);
  return (
    <>
      <nav aria-label="Breadcrumb" className="mb-2 text-sm">
        <Link to="/edges" className="text-action hover:underline">Edges</Link>
      </nav>
      <QueryView query={edge} skeleton={<Skeleton className="mb-6 h-40" />}>
        {(node) => (
          <>
            <PageHeader title={node.name} description={`${node.host}:${node.port}${node.region ? `, ${node.region}` : ""}`}>
              <PeriodPicker state={state} />
              {can("nodes.write") && <EdgeActions edge={node} onEdit={() => setEditing(true)} onRemoved={() => void navigate("/edges")} />}
            </PageHeader>
            <Panel className="mb-5">
              <Current edge={node} />
            </Panel>
            <Dialog open={editing} onClose={() => setEditing(false)} title={`Change ${node.name}`}>
              <EdgeForm edge={node} onDone={() => setEditing(false)} />
            </Dialog>
          </>
        )}
      </QueryView>
      <div className="grid gap-5 xl:grid-cols-2">
        <TimeChart title="Requests" query={metrics} lines={[{ name: "requests", label: "Requests", color: 1 }]} format={perSecond} total={compact} rate />
        <TimeChart title="Response time" query={metrics} lines={LATENCY_LINES} format={milliseconds} />
        <TimeChart title="Cache" query={metrics} lines={CACHE_LINES.slice(0, 2)} format={perSecond} total={compact} stacked rate />
        <TimeChart title="Network traffic" query={metrics} lines={SENT_LINE} format={bytesPerSecond} total={bytes} rate />
        <TimeChart title="CPU" description="Of one processor core" query={metrics} lines={[{ name: "cpu", label: "CPU", color: 1 }]} format={percent} total={() => ""} />
        <TimeChart title="Memory" query={metrics} lines={[{ name: "memory", label: "Memory", color: 1 }]} format={bytes} total={() => ""} />
        <Panel title="Events" className="xl:col-span-2">
          <QueryView query={health} isEmpty={({ events }) => events.length === 0} empty="Nothing has happened to this edge yet.">
            {({ events }) => <EventList events={events} withNode={false} />}
          </QueryView>
        </Panel>
      </div>
    </>
  );
}

function Current({ edge }: { edge: Edge }) {
  const { current } = edge;
  const figures = [
    ["Requests", perSecond(current?.requests_per_second)],
    ["Response, 95%", milliseconds(current?.latency_p95_ms)],
    ["From cache", share(current?.hit_ratio)],
    ["CPU", percent(current?.cpu_percent)],
    ["Memory", bytes(current?.memory_bytes)],
    ["Running for", duration(current?.uptime_seconds)],
  ];
  return (
    <dl className="grid grid-cols-2 gap-x-6 gap-y-4 md:grid-cols-4 2xl:grid-cols-8">
      <div className="col-span-2">
        <dt className="text-sm text-muted">State</dt>
        <dd><StateBadge state={edge.state} className="text-lg" /></dd>
        {edge.reasons.map((reason) => <dd key={reason} className="text-sm text-muted">{reason}</dd>)}
      </div>
      {figures.map(([label, value]) => (
        <div key={label}>
          <dt className="text-sm text-muted">{label}</dt>
          <dd className="figure text-lg font-semibold">{value}</dd>
        </div>
      ))}
    </dl>
  );
}
