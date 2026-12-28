import { useQueryClient } from "@tanstack/react-query";
import { createContext, type ReactNode, useContext, useEffect, useState } from "react";
import { toast } from "sonner";
import { useAuth } from "@/context/auth";
import type { LiveMessage } from "@/types/api";

export type LiveMetrics = Extract<LiveMessage, { type: "metrics" }>;
interface Live {
  state: "connecting" | "connected" | "interrupted";
  /** The latest measurements, newest last. */
  history: LiveMetrics[];
}

const LiveContext = createContext<Live>({ state: "connecting", history: [] });
/** Five minutes at one message every five seconds. */
const KEEP = 60;
const MAX_WAIT_MS = 30_000;

/** Keeps a connection to the server while somebody is logged in. What arrives goes into
 *  the same store as everything else, so a page never shows two different truths. */
export function LiveProvider({ children }: { children: ReactNode }) {
  const client = useQueryClient();
  const { me, can, reload } = useAuth();
  const [live, setLive] = useState<Live>({ state: "connecting", history: [] });
  const wanted = Boolean(me) && can("metrics.read");
  const preferences = me?.preferences;
  const notifyNodes = preferences?.notify_node_failure ?? true;
  const notifyOrigins = preferences?.notify_origin_failure ?? true;
  const notifyErrors = preferences?.notify_error_rate ?? true;

  useEffect(() => {
    if (!wanted) return;
    let socket: WebSocket | undefined;
    let timer: ReturnType<typeof setTimeout> | undefined;
    let ended = false;
    let failures = 0;
    let manyErrors = false;

    const receive = (message: LiveMessage) => {
      if (message.type === "metrics") {
        client.setQueryData(["/edges", {}], message.edges);
        setLive(({ history }) => ({ state: "connected", history: [...history, message].slice(-KEEP) }));
        const many = message.errors_per_second > 1 && message.errors_per_second > 0.05 * message.requests_per_second;
        if (many && !manyErrors && notifyErrors) toast.error("More than 5% of the answers are server errors.");
        manyErrors = many;
      } else if (message.type === "event") {
        const { kind, node, detail } = message.event;
        const isOrigin = kind === "degraded";
        if (isOrigin ? notifyOrigins : notifyNodes) {
          if (kind === "offline" || kind === "degraded") toast.error(`${node} is ${kind}`, { description: detail });
          if (kind === "online") toast.success(`${node} is online`);
          if (kind === "config_rejected") toast.error(`${node} does not accept the settings`, { description: detail });
        }
        void client.invalidateQueries({ predicate: ({ queryKey }) => /^\/(edges|origins|system|loadbalancer\/events|config\/rollout)/.test(String(queryKey[0])) });
      } else {
        void reload();
      }
    };
    const connect = () => {
      socket = new WebSocket(`${location.protocol === "https:" ? "wss" : "ws"}://${location.host}/api/live`);
      socket.onopen = () => {
        // Whatever happened while there was no connection has to be asked for.
        if (failures > 0) void client.invalidateQueries();
        failures = 0;
        setLive((old) => ({ ...old, state: "connected" }));
      };
      socket.onmessage = ({ data }) => receive(JSON.parse(String(data)) as LiveMessage);
      socket.onclose = () => {
        if (ended) return;
        failures++;
        // Not at the first hiccup, and with a pause that grows and differs per browser.
        if (failures > 1) setLive((old) => ({ ...old, state: "interrupted" }));
        timer = setTimeout(connect, Math.min(1000 * 2 ** (failures - 1), MAX_WAIT_MS) * (0.75 + Math.random() / 2));
      };
    };
    connect();
    return () => {
      ended = true;
      clearTimeout(timer);
      socket?.close();
      setLive({ state: "connecting", history: [] });
    };
  }, [wanted, client, reload, notifyNodes, notifyOrigins, notifyErrors]);

  return <LiveContext value={live}>{children}</LiveContext>;
}
export const useLive = () => useContext(LiveContext);
