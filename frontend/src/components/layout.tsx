import type { UseQueryResult } from "@tanstack/react-query";
import type { ReactNode } from "react";
import { Button } from "@/components/ui/button";
import type { ApiError } from "@/api/client";
import { cn } from "@/utils/cn";

export function PageHeader({ title, children, description }: { title: string; description?: ReactNode; children?: ReactNode }) {
  return (
    <header className="mb-6 flex flex-wrap items-end justify-between gap-x-6 gap-y-3">
      <div>
        <h1 className="text-2xl">{title}</h1>
        {description && <p className="mt-1 max-w-[70ch] text-muted">{description}</p>}
      </div>
      {children && <div className="flex flex-wrap items-center gap-2">{children}</div>}
    </header>
  );
}

interface PanelProps {
  title?: string;
  description?: ReactNode;
  actions?: ReactNode;
  className?: string;
  /** For tables, which reach the edges. */
  flush?: boolean;
  children: ReactNode;
}
export function Panel({ title, description, actions, className, flush, children }: PanelProps) {
  return (
    <section className={cn("min-w-0 rounded-lg border bg-panel", className)} aria-label={title}>
      {title && (
        <div className="flex flex-wrap items-start justify-between gap-3 px-5 pt-4 pb-3">
          <div>
            <h2 className="text-base">{title}</h2>
            {description && <p className="max-w-[70ch] text-sm text-muted">{description}</p>}
          </div>
          {actions && <div className="flex flex-wrap items-center gap-2">{actions}</div>}
        </div>
      )}
      <div className={cn(!flush && "px-5 pb-5", !flush && !title && "pt-5")}>{children}</div>
    </section>
  );
}

export const Skeleton = ({ className }: { className?: string }) => (
  <div className={cn("h-32 animate-pulse rounded-md bg-raised", className)} role="status" aria-label="Loading" />
);

export function Problem({ error, retry }: { error: ApiError; retry: () => void }) {
  return (
    <div role="alert" className="flex flex-wrap items-center justify-between gap-3 rounded-md border border-critical/40 p-4">
      <p>
        <strong className="font-semibold">Could not load this.</strong> {error.message}
      </p>
      <Button variant="outline" size="sm" onClick={retry}>
        Try again
      </Button>
    </div>
  );
}

export const Empty = ({ children }: { children: ReactNode }) => (
  <p className="rounded-md bg-raised px-4 py-8 text-center text-muted">{children}</p>
);

interface QueryViewProps<T> {
  query: Pick<UseQueryResult<T, ApiError>, "data" | "error" | "refetch">;
  /** Shown instead of the children if this is true for the data. */
  isEmpty?: (data: T) => boolean;
  empty?: ReactNode;
  skeleton?: ReactNode;
  children: (data: T) => ReactNode;
}
/** Every part of a page that needs data has four faces: loading, problem, nothing yet, data. */
export function QueryView<T>({ query, isEmpty, empty, skeleton, children }: QueryViewProps<T>) {
  if (query.data === undefined) {
    return query.error ? <Problem error={query.error} retry={() => void query.refetch()} /> : (skeleton ?? <Skeleton />);
  }
  return <>{isEmpty?.(query.data) ? <Empty>{empty}</Empty> : children(query.data)}</>;
}
