import type { ReactNode } from "react";
import { Button } from "@/components/ui/button";
import { cn } from "@/utils/cn";

export interface Column<T> {
  header: string;
  cell: (row: T) => ReactNode;
  /** Numbers stand on the right, so that their digits line up. */
  numeric?: boolean;
  className?: string;
}
interface Props<T> {
  label: string;
  columns: Column<T>[];
  rows: T[];
  rowKey: (row: T, index: number) => string | number;
  /** If there are more pages. */
  more?: { load: () => void; busy: boolean };
}

export function DataTable<T>({ label, columns, rows, rowKey, more }: Props<T>) {
  return (
    <>
      <div className="overflow-x-auto" tabIndex={0} role="region" aria-label={label}>
        <table className="w-full text-left text-sm">
          <thead>
            <tr className="border-y bg-raised text-muted">
              {columns.map(({ header, numeric }) => (
                <th key={header} scope="col" className={cn("px-3 py-2 font-medium whitespace-nowrap first:pl-5 last:pr-5", numeric && "text-right")}>
                  {header}
                </th>
              ))}
            </tr>
          </thead>
          <tbody>
            {rows.map((row, index) => (
              <tr key={rowKey(row, index)} className="border-b last:border-b-0 hover:bg-raised/60">
                {columns.map(({ header, cell, numeric, className }) => (
                  <td key={header} className={cn("px-3 py-2.5 align-top first:pl-5 last:pr-5", numeric && "text-right", className)}>
                    {cell(row)}
                  </td>
                ))}
              </tr>
            ))}
          </tbody>
        </table>
      </div>
      {more && (
        <div className="border-t p-3 text-center">
          <Button variant="outline" size="sm" onClick={more.load} busy={more.busy}>
            Load more
          </Button>
        </div>
      )}
    </>
  );
}
