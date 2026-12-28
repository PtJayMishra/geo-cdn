// Names for the types generated from docs/platform/openapi.yaml.
import type { components } from "@/api/schema";

type Schemas = components["schemas"];

export type Permission = Schemas["Permission"];
export type Role = Schemas["Role"];
export type NodeState = Schemas["NodeState"];
export type Me = Schemas["Me"];
export type Preferences = Schemas["Preferences"];
export type User = Schemas["User"];
export type UserInput = Schemas["UserInput"];
export type ApiKey = Schemas["ApiKey"];
export type AuditLog = Schemas["AuditLog"];
export type Overview = Schemas["Overview"];
export type Series = Schemas["Series"];
export type NodeEvent = Schemas["NodeEvent"];
export type Edge = Schemas["Edge"];
export type EdgeInput = Schemas["EdgeInput"];
export type Origin = Schemas["Origin"];
export type OriginInput = Schemas["OriginFields"];
export type CacheStats = Schemas["CacheStats"];
export type CacheObject = Schemas["CacheObject"];
export type CachePolicy = Schemas["CachePolicy"];
export type CacheConfig = Schemas["CacheConfig"];
export type Purge = Schemas["Purge"];
export type LoadBalancerConfig = Schemas["LoadBalancerConfig"];
export type CdnConfig = Schemas["CdnConfig"];
export type AccessLog = Schemas["AccessLog"];
export type ErrorLog = Schemas["ErrorLog"];
export type LiveMessage = Schemas["LiveMessage"];

export interface Share {
  edge: string;
  requests: number;
  failures: number;
  share: number | null;
  sent_bytes: number;
}
export interface Rollout {
  version: number;
  nodes: { name: string; version: number | null; error: string | null }[];
}
export interface SystemPart {
  name: string;
  kind: "router" | "edge" | "origin" | "api" | "database" | "redis";
  state: NodeState;
  detail: string;
}
export interface Page<T> {
  data: T[];
  next_cursor: string | null;
}
