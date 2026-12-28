import type { NodeEvent } from "@/types/api";
import { dateTime } from "@/utils/format";

const WORDS: Record<NodeEvent["kind"], string> = {
  online: "came online",
  offline: "went offline",
  degraded: "has problems",
  maintenance: "went into maintenance",
  config_applied: "took over new settings",
  config_rejected: "refused new settings",
};

export const EventList = ({ events, withNode = true }: { events: NodeEvent[]; withNode?: boolean }) => (
  <ol className="divide-y">
    {events.map((event) => (
      <li key={event.id} className="grid gap-x-4 py-2 text-sm sm:grid-cols-[11.5rem_1fr]">
        <time dateTime={event.at} className="figure text-muted">{dateTime(event.at)}</time>
        <span>
          {withNode && <strong className="font-semibold">{event.node} </strong>}
          {withNode ? WORDS[event.kind] : WORDS[event.kind].charAt(0).toUpperCase() + WORDS[event.kind].slice(1)}
          {event.detail && <span className="text-muted">: {event.detail}</span>}
        </span>
      </li>
    ))}
  </ol>
);
