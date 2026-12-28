import { useInfiniteQuery, useMutation, useQuery, useQueryClient } from "@tanstack/react-query";
import { toast } from "sonner";
import { type ApiError, change, get, getPage } from "@/api/client";
import type * as Api from "@/types/api";

/** How often pages ask again while there is no live connection. */
export const REFRESH_MS = 10_000;

export interface Period {
  from?: string;
  to?: string;
}
type Filter = Record<string, string | undefined>;

const useGet = <T>(url: string, query?: Filter, options: { refresh?: number | false; enabled?: boolean } = {}) =>
  useQuery<T, ApiError>({
    queryKey: [url, query ?? {}],
    queryFn: () => get<T>(url, query),
    refetchInterval: options.refresh ?? REFRESH_MS,
    enabled: options.enabled,
    placeholderData: (previous) => previous,  // No flicker when the period changes.
  });

/** The period itself moves on, which already asks again. */
const MOVING = { refresh: false } as const;
const period = (p: Period): Filter => ({ from: p.from, to: p.to });

export const useOverview = (p: Period) => useGet<Api.Overview>("/dashboard/overview", period(p), MOVING);
export const useSeries = (url: string, p: Period, node?: string) => useGet<Api.Series>(url, { ...period(p), node }, MOVING);
export const useDistribution = (p: Period, url = "/analytics/edge-distribution") => useGet<Api.Share[]>(url, period(p), MOVING);
export const useEdges = () => useGet<Api.Edge[]>("/edges");
export const useEdge = (id: string) => useGet<Api.Edge>(`/edges/${id}`);
export const useEdgeHealth = (id: string) =>
  useGet<{ state: Api.NodeState; reasons: string[]; events: Api.NodeEvent[] }>(`/edges/${id}/health`);
export const useOrigins = () => useGet<Api.Origin[]>("/origins");
export const useSystemStatus = () => useGet<Api.SystemPart[]>("/system/status");
export const useCacheStats = () =>
  useGet<{ total: Api.CacheStats; edges: { name: string; stats: Api.CacheStats | null }[] }>("/cache/stats");
// Settings are not refreshed in the background: that would overwrite what somebody types.
export const useCacheConfig = () => useGet<Api.CacheConfig>("/cache/config", undefined, { refresh: false });
export const useLoadBalancerConfig = () =>
  useGet<Api.LoadBalancerConfig>("/loadbalancer/config", undefined, { refresh: false });
export const useCdnConfig = () => useGet<Api.CdnConfig>("/config", undefined, { refresh: false });
export const useRollout = (enabled = true) => useGet<Api.Rollout>("/config/rollout", undefined, { enabled, refresh: 3000 });
export const useUsers = () => useGet<Api.User[]>("/users", undefined, { refresh: false });
export const useRoles = () =>
  useGet<{ name: Api.Role; description: string; permissions: Api.Permission[] }[]>("/roles", undefined, { refresh: false });
export const useApiKeys = () => useGet<Api.ApiKey[]>("/api-keys", undefined, { refresh: false });

/** A list that is loaded page by page. */
export const usePages = <T>(url: string, filter: Filter = {}, options: { enabled?: boolean; refresh?: number | false } = {}) =>
  useInfiniteQuery<Api.Page<T>, ApiError, T[], unknown[], string | undefined>({
    queryKey: [url, "pages", filter],
    queryFn: ({ pageParam }) => getPage<T>(url, { ...filter, cursor: pageParam }),
    initialPageParam: undefined,
    getNextPageParam: (last) => last.next_cursor ?? undefined,
    select: (result) => result.pages.flatMap((page) => page.data),
    refetchInterval: options.refresh ?? false,
    enabled: options.enabled,
  });

interface ChangeOptions<T, V> {
  /** Shown when it has worked. */
  done?: string | ((result: T, variables: V) => string);
  /** Beginnings of the addresses whose data is outdated now. */
  outdated: string[];
  /** The caller reports problems itself. */
  silent?: boolean;
}

export function useChange<V = void, T = void>(run: (variables: V) => Promise<T>, options: ChangeOptions<T, V>) {
  const client = useQueryClient();
  return useMutation<T, ApiError, V>({
    mutationFn: run,
    onSuccess: async (result, variables) => {
      if (options.done) toast.success(typeof options.done === "string" ? options.done : options.done(result, variables));
      await client.invalidateQueries({
        predicate: (query) => options.outdated.some((start) => String(query.queryKey[0]).startsWith(start)),
      });
    },
    onError: (error) => {
      if (!options.silent) toast.error(error.message);
    },
  });
}
export { change };
