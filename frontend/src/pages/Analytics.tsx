import { useSearchParams } from "react-router";
import { LATENCY_LINES, SENT_LINE, STATUS_LINES, totalOf } from "@/components/charts";
import { PageHeader, Panel, QueryView } from "@/components/layout";
import { PeriodPicker } from "@/components/PeriodPicker";
import { TimeChart } from "@/components/TimeChart";
import { Select } from "@/components/ui/field";
import { useAuth } from "@/context/auth";
import { useDistribution, useEdges, useSeries } from "@/hooks/queries";
import { usePeriod } from "@/hooks/usePeriod";
import { bytes, bytesPerSecond, compact, count, milliseconds, perSecond, share } from "@/utils/format";

export default function Analytics() {
  const { can } = useAuth();
  const state = usePeriod();
  const [params, setParams] = useSearchParams();
  const node = params.get("node") ?? undefined;
  const requests = useSeries("/analytics/requests", state.period, node);
  const latency = useSeries("/analytics/latency", state.period, node);
  const bandwidth = useSeries("/analytics/bandwidth", state.period, node);
  const errors = useSeries("/analytics/errors", state.period, node);
  const distribution = useDistribution(state.period);
  const codes = STATUS_LINES.map((line) => ({ ...line, value: totalOf(requests.data, line.name) ?? 0 }));
  const total = codes.reduce((sum, { value }) => sum + value, 0);
  const chooseNode = (name: string) =>
    setParams((old) => {
      const next = new URLSearchParams(old);
      if (name) next.set("node", name);
      else next.delete("node");
      return next;
    });
  return (
    <>
      <PageHeader title="Analytics">
        {can("nodes.read") && <NodeFilter value={node ?? ""} onChange={chooseNode} />}
        <PeriodPicker state={state} />
      </PageHeader>
      <div className="grid gap-5 xl:grid-cols-2">
        <TimeChart title="Requests" query={requests} lines={STATUS_LINES} format={perSecond} total={compact} stacked rate />
        <TimeChart title="Response time" description="Half, 95% and 99% of all answers were at least this fast." query={latency} lines={LATENCY_LINES} format={milliseconds} />
        <TimeChart title="Bandwidth" query={bandwidth} lines={SENT_LINE} format={bytesPerSecond} total={bytes} rate />
        <TimeChart title="Errors" query={errors} lines={[STATUS_LINES[2], STATUS_LINES[3], { name: "origin_failures", label: "Origin did not answer", color: 5 }]} format={perSecond} total={compact} rate />
        <Panel title="Status codes">
          <QueryView query={requests} isEmpty={() => total === 0} empty="No requests in this period.">
            {() => <Bars rows={codes.map(({ name, label, color, value }) => ({ key: name, label, color, share: value / total, text: `${count(value)}, ${share(value / total)}` }))} />}
          </QueryView>
        </Panel>
        <Panel title="Distribution across edges">
          <QueryView query={distribution} isEmpty={(list) => list.every((edge) => edge.requests === 0)} empty="No requests in this period.">
            {(list) => (
              <Bars rows={list.map((edge) => ({ key: edge.edge, label: edge.edge, color: 1, share: edge.share ?? 0, text: `${share(edge.share)}, ${compact(edge.requests)} requests, ${bytes(edge.sent_bytes)}` }))} />
            )}
          </QueryView>
        </Panel>
      </div>
      <p className="mt-5 text-sm text-muted">Where visitors come from is not shown: this installation has no location database, and guesses would be misleading.</p>
    </>
  );
}

export function NodeFilter({ value, onChange }: { value: string; onChange: (name: string) => void }) {
  const edges = useEdges();
  return (
    <Select aria-label="Node" className="w-44" value={value} onChange={(event) => onChange(event.target.value)}>
      <option value="">Whole CDN</option>
      {edges.data?.map(({ name }) => <option key={name}>{name}</option>)}
    </Select>
  );
}

interface Bar {
  key: string;
  label: string;
  color: number;
  /** 0 to 1 */
  share: number;
  text: string;
}
/** Shares of a whole, each with its figure written next to it. */
export const Bars = ({ rows }: { rows: Bar[] }) => (
  <ul className="grid gap-4">
    {rows.map((row) => (
      <li key={row.key}>
        <div className="mb-1 flex justify-between gap-3 text-sm">
          <span>{row.label}</span>
          <span className="figure font-medium">{row.text}</span>
        </div>
        <div className="h-2.5 rounded-r bg-raised" aria-hidden>
          <div className="h-full rounded-r" style={{ width: `${row.share * 100}%`, background: `var(--series-${row.color})` }} />
        </div>
      </li>
    ))}
  </ul>
);
