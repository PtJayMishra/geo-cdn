import axios, { AxiosError, type AxiosRequestConfig } from "axios";

/** What went wrong, in words for the person in front of the screen. */
export class ApiError extends Error {
  constructor(
    message: string,
    /** Zero if there was no answer. */
    readonly status: number,
    /** Problem by field, for forms. */
    readonly fields: Record<string, string> = {},
  ) {
    super(message);
  }
}

/** Exported for tests only. */
export const http = axios.create({
  baseURL: "/api",
  timeout: 20_000,
  // Other websites cannot send this header, which protects against forged requests.
  headers: { "X-CDN-Request": "1" },
});

let onSessionEnd = () => {};
/** Called when the server no longer accepts the session. */
export const setSessionEndHandler = (handler: () => void) => {
  onSessionEnd = handler;
};

function toApiError(error: unknown): ApiError {
  if (!(error instanceof AxiosError)) throw error;
  const status = error.response?.status ?? 0;
  const body = error.response?.data?.error as { message?: string; fields?: Record<string, string> } | undefined;
  if (body?.message) return new ApiError(body.message, status, body.fields);
  if (status === 0) return new ApiError("The server does not answer. Check your connection and try again.", 0);
  return new ApiError(`The server answered with an error (${status}).`, status);
}

async function send<T>(config: AxiosRequestConfig): Promise<T> {
  try {
    return (await http.request<T>(config)).data;
  } catch (error) {
    const problem = toApiError(error);
    if (problem.status === 401 && !config.url?.startsWith("/auth/")) onSessionEnd();
    throw problem;
  }
}

type Query = Record<string, string | number | undefined>;
const clean = (query?: Query) =>
  query && Object.fromEntries(Object.entries(query).filter(([, value]) => value !== undefined && value !== ""));

/** The "data" of the answer. */
export const get = async <T>(url: string, query?: Query) => (await send<{ data: T }>({ url, params: clean(query) })).data;
/** For lists that come in pages. */
export const getPage = <T>(url: string, query?: Query) =>
  send<{ data: T[]; next_cursor: string | null }>({ url, params: clean(query) });
export const change = async <T = void>(method: "POST" | "PUT" | "DELETE", url: string, data?: unknown) =>
  (await send<{ data: T } | undefined>({ method, url, data }))?.data as T;
