// The real app with all its parts; only the network is replaced.
import { QueryClient, QueryClientProvider } from "@tanstack/react-query";
import { act, render, screen, waitFor, within } from "@testing-library/react";
import userEvent from "@testing-library/user-event";
import { AxiosError, type AxiosAdapter, type InternalAxiosRequestConfig } from "axios";
import { MemoryRouter } from "react-router";
import { Toaster } from "sonner";
import { afterEach, beforeEach, expect, test, vi } from "vitest";
import { http } from "@/api/client";
import { App } from "@/App";
import { AuthProvider } from "@/context/auth";
import { LiveProvider } from "@/context/live";
import type { Edge, LiveMessage, Me, Permission } from "@/types/api";

const ALL: Permission[] = ["metrics.read", "nodes.read", "nodes.write", "cache.read", "cache.purge", "config.read", "config.write", "logs.read", "users.manage", "audit.read"];
const me = (permissions = ALL): Me => ({
  user: { id: 1, email: "ann@example.com", display_name: "Ann", role: "admin", enabled: true, created_at: "2026-01-01T00:00:00Z", last_login_at: null },
  permissions,
  preferences: { theme: "system", notify_node_failure: true, notify_origin_failure: true, notify_error_rate: true },
});
const edge = (part: Partial<Edge> = {}): Edge => ({
  id: 1, name: "edge-1", host: "edge1", port: 8081, region: "", weight: 1, desired_state: "enabled", state: "online", reasons: [], created_at: "2026-01-01T00:00:00Z",
  current: { cpu_percent: 1, memory_bytes: 1024, uptime_seconds: 60, requests_per_second: 5, sent_bytes_per_second: 10, latency_p95_ms: 2, hit_ratio: 0.9 },
  ...part,
});
const series = { resolution_seconds: 10, times: ["2026-01-01T00:00:00Z", "2026-01-01T00:00:10Z"], lines: ["1xx", "2xx", "3xx", "4xx", "5xx"].map((name) => ({ name, unit: "requests", total: 100, values: [50, null] })) };
const overview = { requests: 1234, sent_bytes: 2048, hit_ratio: 0.75, miss_ratio: 0.25, error_ratio: null, latency_average_ms: 1.5, edges_online: 1, edges_total: 1, origins: [{ name: "main", state: "online" }], by_status_class: {} };
const cdnConfig = { version: 7, domains: [], compression: { gzip: true, brotli: true, min_bytes: 512 }, allowed_methods: ["GET"], response_headers: [], redirect_to_https: false, rate_limit: { requests_per_second: 200, burst: 400 } };

type Answer = { status?: number; body?: unknown };
let answers: Record<string, Answer | ((body: unknown) => Answer)>;
let sent: { call: string; body: unknown; headers: Record<string, unknown> }[];

const adapter: AxiosAdapter = async (config: InternalAxiosRequestConfig) => {
  const call = `${config.method?.toUpperCase()} ${config.url}`;
  const body = config.data ? JSON.parse(config.data as string) : undefined;
  sent.push({ call, body, headers: { ...config.headers } });
  const found = answers[call];
  const { status = 200, body: data } = (typeof found === "function" ? found(body) : found) ?? { status: 404, body: { error: { message: `no answer for ${call}` } } };
  const response = { data, status, statusText: "", headers: {}, config };
  if (status >= 400) throw new AxiosError("failed", undefined, config, null, response);
  return response;
};

class FakeSocket {
  static all: FakeSocket[] = [];
  onopen?: () => void;
  onmessage?: (event: { data: string }) => void;
  onclose?: () => void;
  constructor(readonly url: string) {
    FakeSocket.all.push(this);
  }
  close() {}
  say(message: LiveMessage) {
    act(() => this.onmessage?.({ data: JSON.stringify(message) }));
  }
}

const show = (path = "/") => {
  const client = new QueryClient({ defaultOptions: { queries: { retry: false } } });
  render(
    <QueryClientProvider client={client}>
      <MemoryRouter initialEntries={[path]}>
        <AuthProvider>
          <LiveProvider>
            <App />
          </LiveProvider>
        </AuthProvider>
      </MemoryRouter>
      <Toaster />
    </QueryClientProvider>,
  );
  return userEvent.setup();
};
const bodies = (call: string) => sent.filter((request) => request.call === call).map(({ body }) => body);

beforeEach(() => {
  sent = [];
  FakeSocket.all = [];
  answers = {
    "GET /auth/me": { body: { data: me() } },
    "GET /auth/options": { body: { data: { registration: false, password_mail: false } } },
    "GET /edges": { body: { data: [edge()] } },
    "GET /dashboard/overview": { body: { data: overview } },
    "GET /dashboard/traffic": { body: { data: series } },
    "GET /dashboard/cache": { body: { data: { ...series, lines: [] } } },
    "GET /dashboard/bandwidth": { body: { data: series } },
    "GET /config": { body: { data: cdnConfig } },
    "GET /config/rollout": { body: { data: { version: 7, nodes: [] } } },
  };
  vi.stubGlobal("WebSocket", FakeSocket);
  vi.stubGlobal("ResizeObserver", class { observe() {} unobserve() {} disconnect() {} });
  Element.prototype.hasPointerCapture ??= () => false;
  Element.prototype.scrollIntoView ??= () => {};
  http.defaults.adapter = adapter;
});
afterEach(() => vi.unstubAllGlobals());

test("asks for a login, reports a wrong one, and returns to the wanted page", async () => {
  answers["GET /auth/me"] = { status: 401, body: { error: { message: "please log in" } } };
  answers["POST /auth/login"] = (body) => ((body as { password: string }).password === "right" ? { body: { data: me() } } : { status: 401, body: { error: { message: "wrong" } } });
  const user = show("/configuration");
  await user.click(await screen.findByRole("button", { name: "Log in" }));
  expect(await screen.findByText("Enter your password")).toBeInTheDocument();
  expect(bodies("POST /auth/login")).toHaveLength(0);
  await user.type(screen.getByLabelText("Email address"), "ann@example.com");
  await user.type(screen.getByLabelText("Password"), "wrong");
  await user.click(screen.getByRole("button", { name: "Log in" }));
  expect(await screen.findByText("Wrong email address or password.")).toBeInTheDocument();
  await user.clear(screen.getByLabelText("Password"));
  await user.type(screen.getByLabelText("Password"), "right");
  await user.click(screen.getByRole("button", { name: "Log in" }));
  expect(await screen.findByRole("heading", { name: "Configuration" })).toBeInTheDocument();
  expect(sent.every(({ headers }) => headers["X-CDN-Request"] === "1")).toBe(true);
});

test("shows figures of the server, and no zero where there is no measurement", async () => {
  show();
  expect(await screen.findByText("1,234", {}, { timeout: 8000 })).toBeInTheDocument();
  const errors = screen.getByText("Server errors").parentElement!;
  expect(within(errors).getByText("–")).toBeInTheDocument();
  expect(screen.getAllByText("75%").length).toBeGreaterThan(0);
});

test("every chart can be read as a table", async () => {
  const user = show();
  const chart = await screen.findByRole("region", { name: "Requests" }, { timeout: 8000 });
  await user.click(await within(chart).findByRole("button", { name: "Show table" }));
  expect(within(chart).getAllByRole("row")).toHaveLength(2);  // The head and the one measurement.
  expect(within(chart).getAllByText("5.0/s").length).toBeGreaterThan(0);  // 50 in 10 seconds.
});

test("hides what the role does not allow", async () => {
  answers["GET /auth/me"] = { body: { data: me(["metrics.read", "nodes.read"]) } };
  show("/logs");
  expect(await screen.findByRole("heading", { name: "Not for your role" })).toBeInTheDocument();
  const menu = screen.getByRole("navigation", { name: "Main" });
  expect(within(menu).queryByText("Logs")).not.toBeInTheDocument();
  expect(within(menu).getByText("Edges")).toBeInTheDocument();
});

test("reports a problem and tries again", async () => {
  answers["GET /edges"] = { status: 503, body: { error: { message: "the database cannot be reached" } } };
  const user = show("/edges");
  expect(await screen.findByText(/the database cannot be reached/)).toBeInTheDocument();
  answers["GET /edges"] = { body: { data: [edge()] } };
  await user.click(screen.getByRole("button", { name: "Try again" }));
  expect(await screen.findByRole("link", { name: "edge-1" })).toBeInTheDocument();
});

test("goes back to the login when the session has ended", async () => {
  answers["GET /edges"] = { status: 401, body: { error: { message: "please log in" } } };
  show("/edges");
  expect(await screen.findByRole("heading", { name: "Log in to CDN control" })).toBeInTheDocument();
});

test("adds an edge and shows what the server has against it", async () => {
  answers["POST /edges"] = (body) => ((body as Edge).host === "taken" ? { status: 422, body: { error: { message: "some values are not valid", fields: { host: "is an address that is not allowed here" } } } } : { status: 201, body: { data: edge({ name: "edge-9" }) } });
  const user = show("/edges");
  await user.click(await screen.findByRole("button", { name: "Add edge" }));
  const dialog = await screen.findByRole("dialog");
  await user.type(within(dialog).getByLabelText("Name"), "edge 9");
  await user.type(within(dialog).getByLabelText("Host"), "taken");
  await user.click(within(dialog).getByRole("button", { name: "Add edge" }));
  expect(await within(dialog).findByText(/Use letters, digits/)).toBeInTheDocument();
  await user.clear(within(dialog).getByLabelText("Name"));
  await user.type(within(dialog).getByLabelText("Name"), "edge-9");
  await user.click(within(dialog).getByRole("button", { name: "Add edge" }));
  expect(await within(dialog).findByText("Is an address that is not allowed here")).toBeInTheDocument();
  await user.clear(within(dialog).getByLabelText("Host"));
  await user.type(within(dialog).getByLabelText("Host"), "edge9");
  await user.click(within(dialog).getByRole("button", { name: "Add edge" }));
  await waitFor(() => expect(screen.queryByRole("dialog")).not.toBeInTheDocument());
  expect(bodies("POST /edges").at(-1)).toEqual({ name: "edge-9", host: "edge9", port: 8081, region: "", weight: 1, desired_state: "enabled" });
});

test("removes an edge only after its name was typed", async () => {
  answers["DELETE /edges/1"] = { status: 204 };
  const user = show("/edges");
  await user.click(await screen.findByRole("button", { name: "Actions for edge-1" }));
  await user.click(await screen.findByRole("menuitem", { name: "Remove" }));
  const dialog = await screen.findByRole("dialog");
  expect(within(dialog).getByRole("button", { name: "Remove" })).toBeDisabled();
  await user.type(within(dialog).getByLabelText("Type edge-1 to confirm"), "edge-1");
  await user.click(within(dialog).getByRole("button", { name: "Remove" }));
  await waitFor(() => expect(bodies("DELETE /edges/1")).toHaveLength(1));
});

test("saves settings, and does not overwrite those of somebody else", async () => {
  answers["PUT /config"] = { status: 409, body: { error: { message: "somebody else has changed the settings meanwhile" } } };
  const user = show("/configuration");
  await user.click(await screen.findByLabelText("Compress with Brotli"));
  await user.click(screen.getByRole("button", { name: "Save changes" }));
  await user.click(within(await screen.findByRole("dialog")).getByRole("button", { name: "Save changes" }));
  expect(await screen.findByText("Somebody else has changed these settings meanwhile.")).toBeInTheDocument();
  expect(bodies("PUT /config")[0]).toMatchObject({ version: 7, compression: { brotli: false } });
  answers["GET /config"] = { body: { data: { ...cdnConfig, version: 8, domains: ["theirs.example"] } } };
  await user.click(screen.getByRole("button", { name: "Load their version" }));
  expect(await screen.findByText("theirs.example")).toBeInTheDocument();
});

test("live messages change the page, and an interruption is reported", async () => {
  show("/edges");
  expect(await screen.findByText("Online", { selector: "span" })).toBeInTheDocument();
  const [socket] = FakeSocket.all;
  expect(socket?.url).toMatch(/\/api\/live$/);
  act(() => socket?.onopen?.());
  socket?.say({ type: "metrics", at: "2026-01-01T00:00:00Z", requests_per_second: 1, sent_bytes_per_second: 1, hits_per_second: 1, misses_per_second: 0, errors_per_second: 0, edges: [edge({ state: "degraded", reasons: ["cannot reach the origin main"] })] });
  expect(await screen.findByText("cannot reach the origin main")).toBeInTheDocument();
  socket?.say({ type: "event", event: { id: 1, at: "2026-01-01T00:00:00Z", node: "edge-1", kind: "offline", detail: "no answer" } });
  expect(await screen.findByText("edge-1 is offline")).toBeInTheDocument();
  vi.useFakeTimers();
  for (let i = 0; i < 2; i++) {
    act(() => FakeSocket.all.at(-1)?.onclose?.());
    act(() => void vi.advanceTimersByTime(5000));
  }
  vi.useRealTimers();
  expect(FakeSocket.all.length).toBeGreaterThan(2);
  expect(screen.getByText(/Live updates interrupted/)).toBeInTheDocument();
});
