import { Link } from "react-router";
import { StateBadge } from "@/components/StateBadge";
import type { Edge, NodeState, Overview } from "@/types/api";
import { cn } from "@/utils/cn";
import { perSecond, share } from "@/utils/format";

const STROKE: Record<NodeState, string> = {
  online: "var(--action)",
  degraded: "var(--warning-mark)",
  offline: "var(--critical-mark)",
  maintenance: "var(--muted)",
  disabled: "var(--muted)",
};
const ROW = 92;

/** The way of a request: visitors, router, edges, origins. The thicker a line, the more
 *  requests it carries now; a broken line carries none. */
export function DeliveryPath({ edges, origins }: { edges: Edge[]; origins: Overview["origins"] }) {
  const rates = edges.map((edge) => edge.current?.requests_per_second ?? 0);
  const total = rates.reduce((sum, rate) => sum + rate, 0);
  const height = Math.max(edges.length, origins.length, 1) * ROW;
  const y = (index: number, count: number) => (height / (count * 2)) * (2 * index + 1);
  const width = (rate: number) => (total === 0 ? 2 : 2 + (rate / total) * 14);

  return (
    <div>
      <div className="hidden items-center lg:grid" style={{ gridTemplateColumns: "9rem 5rem minmax(13rem,1fr) 10rem minmax(9rem,13rem)", height }}>
        <Station title="Visitors" note={`${perSecond(total)} now`} />
        <svg viewBox={`0 0 100 ${height}`} preserveAspectRatio="none" className="h-full w-full" aria-hidden>
          {edges.map((edge, index) => (
            <Way key={edge.id} from={height / 2} to={y(index, edges.length)} state={edge.state} width={width(rates[index] ?? 0)} moving={(rates[index] ?? 0) > 0} />
          ))}
        </svg>
        <ul className="grid h-full" style={{ gridTemplateRows: `repeat(${Math.max(edges.length, 1)}, 1fr)` }}>
          {edges.map((edge, index) => (
            <li key={edge.id} className="grid items-center">
              <EdgeCard edge={edge} part={total === 0 ? null : (rates[index] ?? 0) / total} />
            </li>
          ))}
        </ul>
        <svg viewBox={`0 0 100 ${height}`} preserveAspectRatio="none" className="h-full w-full" aria-hidden>
          {edges.flatMap((edge, index) => {
            const missed = (rates[index] ?? 0) * (1 - (edge.current?.hit_ratio ?? 1));
            return origins.map((origin, position) => (
              <Way key={`${edge.id}-${origin.name}`} from={y(index, edges.length)} to={y(position, origins.length)} state={origin.state} width={position === 0 ? width(missed) : 2} moving={position === 0 && missed > 0} quiet />
            ));
          })}
        </svg>
        <ul className="grid h-full" style={{ gridTemplateRows: `repeat(${Math.max(origins.length, 1)}, 1fr)` }}>
          {origins.map((origin) => (
            <li key={origin.name} className="grid items-center">
              <Link to="/origins" className="block rounded-md border bg-panel px-3 py-2 hover:bg-raised">
                <span className="block font-semibold">{origin.name}</span>
                <StateBadge state={origin.state} className="text-sm" />
              </Link>
            </li>
          ))}
        </ul>
      </div>

      {/* On narrow screens the same as a list. */}
      <ul className="grid gap-2 lg:hidden">
        {edges.map((edge, index) => (
          <li key={edge.id}>
            <EdgeCard edge={edge} part={total === 0 ? null : (rates[index] ?? 0) / total} />
          </li>
        ))}
        {origins.map((origin) => (
          <li key={origin.name} className="flex justify-between rounded-md border px-3 py-2">
            <span><span className="text-muted">Origin</span> <strong className="font-semibold">{origin.name}</strong></span>
            <StateBadge state={origin.state} className="text-sm" />
          </li>
        ))}
      </ul>
    </div>
  );
}

const Station = ({ title, note }: { title: string; note: string }) => (
  <div className="rounded-md bg-harbor px-3 py-3 text-white">
    <span className="block font-semibold">{title}</span>
    <span className="figure text-sm text-[#b9c8ea]">{note}</span>
  </div>
);

function EdgeCard({ edge, part }: { edge: Edge; part: number | null }) {
  return (
    <Link to={`/edges/${edge.id}`} className="block rounded-md border bg-panel px-3 py-2 hover:bg-raised">
      <span className="flex items-baseline justify-between gap-3">
        <span className="truncate font-semibold">{edge.name}</span>
        <span className="figure text-sm">{part === null ? "No requests now" : `${share(part)} of requests`}</span>
      </span>
      <span className="flex items-baseline justify-between gap-3 text-sm">
        <StateBadge state={edge.state} />
        <span className="figure text-muted">{share(edge.current?.hit_ratio)} from cache</span>
      </span>
    </Link>
  );
}

interface WayProps {
  from: number;
  to: number;
  state: NodeState;
  width: number;
  moving: boolean;
  quiet?: boolean;
}
function Way({ from, to, state, width, moving, quiet }: WayProps) {
  const path = `M0 ${from} C50 ${from} 50 ${to} 100 ${to}`;
  const broken = state === "offline" || state === "maintenance" || state === "disabled";
  return (
    <g fill="none" stroke={STROKE[state]} vectorEffect="non-scaling-stroke">
      <path d={path} strokeWidth={broken ? 2 : width} strokeOpacity={quiet ? 0.35 : 0.55} strokeDasharray={broken ? "4 6" : undefined} vectorEffect="non-scaling-stroke" />
      {moving && !broken && (
        <path d={path} strokeWidth={2} strokeDasharray="2 14" strokeLinecap="round" className={cn("delivery-flow", quiet && "opacity-60")} vectorEffect="non-scaling-stroke" />
      )}
    </g>
  );
}
