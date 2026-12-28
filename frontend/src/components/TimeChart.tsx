import { useId, useState } from "react";
import { Bar, BarChart, CartesianGrid, Line, LineChart, ResponsiveContainer, Tooltip, XAxis, YAxis } from "recharts";
import { Empty, Panel, QueryView, Skeleton } from "@/components/layout";
import { Button } from "@/components/ui/button";
import type { useSeries } from "@/hooks/queries";
import type { Series } from "@/types/api";
import { dateTime, NONE } from "@/utils/format";

export interface ChartLine {
  /** As the API calls it. */
  name: string;
  label: string;
  /** 1 to 5. Stays with the line on every page, whatever else is shown. */
  color: 1 | 2 | 3 | 4 | 5;
}
interface Props {
  title: string;
  description?: string;
  query: ReturnType<typeof useSeries>;
  lines: ChartLine[];
  format: (value: number | null | undefined) => string;
  /** Parts of a whole are stacked, other measures drawn as lines. */
  stacked?: boolean;
  /** Counts become rates, so that points mean the same at every resolution. */
  rate?: boolean;
  /** What the figure next to a name in the legend is. */
  total?: (value: number | null | undefined) => string;
}

function axisTime(value: string, resolution: number) {
  const date = new Date(value);
  return resolution === 3600
    ? date.toLocaleDateString("en-GB", { day: "numeric", month: "short" })
    : date.toLocaleTimeString("en-GB", { hour: "2-digit", minute: "2-digit" });
}

export function TimeChart({ title, description, query, lines, format, stacked, rate, total = format }: Props) {
  const [asTable, setAsTable] = useState(false);
  return (
    <Panel
      title={title}
      description={description}
      actions={
        <Button variant="ghost" size="sm" aria-pressed={asTable} onClick={() => setAsTable(!asTable)}>
          {asTable ? "Show chart" : "Show table"}
        </Button>
      }
    >
      <QueryView query={query} skeleton={<Skeleton className="h-64" />}>
        {(series) => <Figure {...{ title, series, lines, format, stacked, rate, total, asTable }} />}
      </QueryView>
    </Panel>
  );
}

type FigureProps = Required<Pick<Props, "title" | "lines" | "format" | "total">> &
  Pick<Props, "stacked" | "rate"> & { series: Series; asTable: boolean };

function Figure({ title, series, lines, format, stacked, rate, total, asTable }: FigureProps) {
  const id = useId();
  const shown = lines.flatMap((line) => {
    const data = series.lines.find(({ name }) => name === line.name);
    return data ? [{ ...line, data }] : [];
  });
  const divisor = rate ? series.resolution_seconds : 1;
  const rows = series.times.map((at, index) => {
    const row: Record<string, string | number | null> = { at };
    for (const { name, data } of shown) {
      const value = data.values[index] ?? null;
      row[name] = value === null ? null : value / divisor;
    }
    return row;
  });
  if (!rows.some((row) => shown.some(({ name }) => row[name] !== null))) {
    return <Empty>Nothing was measured in this period.</Empty>;
  }

  if (asTable) {
    // The latest first; more than this nobody reads row by row.
    const latest = rows.filter((row) => shown.some(({ name }) => row[name] !== null)).slice(-200).reverse();
    return (
      <div className="max-h-72 overflow-auto" tabIndex={0} role="region" aria-label={`${title}, table`}>
        <table className="w-full text-sm">
          <thead className="sticky top-0 bg-panel text-muted">
            <tr>
              <th scope="col" className="py-1.5 text-left font-medium">Time</th>
              {shown.map(({ name, label }) => (
                <th key={name} scope="col" className="py-1.5 pl-4 text-right font-medium">{label}</th>
              ))}
            </tr>
          </thead>
          <tbody>
            {latest.map((row) => (
              <tr key={row.at} className="border-t">
                <td className="py-1.5">{dateTime(String(row.at))}</td>
                {shown.map(({ name }) => (
                  <td key={name} className="py-1.5 pl-4 text-right">{format(row[name] as number | null)}</td>
                ))}
              </tr>
            ))}
          </tbody>
        </table>
      </div>
    );
  }

  // Bars, not areas: a layer that is zero must not leave a coloured outline.
  const Chart = stacked ? BarChart : LineChart;
  return (
    <figure aria-labelledby={id}>
      <figcaption id={id} className="sr-only">
        {title}. The same figures are available as a table.
      </figcaption>
      <ul className="figure mb-3 flex flex-wrap gap-x-5 gap-y-1 text-sm">
        {shown.map(({ name, label, color, data }) => (
          <li key={name} className="flex items-center gap-2">
            <span aria-hidden className="h-1 w-4 rounded-full" style={{ background: `var(--series-${color})` }} />
            <span className="text-muted">{label}</span>
            <span className="font-semibold">{total(data.total)}</span>
          </li>
        ))}
      </ul>
      <div className="h-56">
        <ResponsiveContainer width="100%" height="100%">
          <Chart data={rows} margin={{ top: 4, right: 4, bottom: 0, left: 0 }} barCategoryGap={series.times.length > 100 ? 0 : 1} accessibilityLayer>
            <CartesianGrid vertical={false} stroke="var(--line)" />
            <XAxis
              dataKey="at"
              tickFormatter={(value: string) => axisTime(value, series.resolution_seconds)}
              tick={{ fill: "var(--muted)", fontSize: 12 }}
              tickLine={false}
              axisLine={{ stroke: "var(--muted)", strokeOpacity: 0.5 }}
              minTickGap={48}
            />
            <YAxis
              tickFormatter={(value: number) => format(value)}
              tick={{ fill: "var(--muted)", fontSize: 12 }}
              tickLine={false}
              axisLine={false}
              width={68}
              tickCount={4}
            />
            <Tooltip
              isAnimationActive={false}
              cursor={stacked ? { fill: "var(--muted)", fillOpacity: 0.2 } : { stroke: "var(--muted)" }}
              content={({ active, payload, label }) =>
                active && payload?.length ? (
                  <div className="figure rounded-md border bg-panel px-3 py-2 text-sm shadow-lg">
                    <p className="mb-1 text-muted">{dateTime(String(label))}</p>
                    {shown.map(({ name, label: text, color }) => {
                      const value = payload.find((item) => item.dataKey === name)?.value;
                      return (
                        <p key={name} className="flex items-center gap-2">
                          <span aria-hidden className="h-1 w-3 rounded-full" style={{ background: `var(--series-${color})` }} />
                          {text}
                          <span className="ml-auto pl-4 font-semibold">{typeof value === "number" ? format(value) : NONE}</span>
                        </p>
                      );
                    })}
                  </div>
                ) : null
              }
            />
            {shown.map(({ name, color }) =>
              stacked ? (
                <Bar key={name} dataKey={name} stackId="all" fill={`var(--series-${color})`} isAnimationActive={false} />
              ) : (
                <Line
                  key={name}
                  dataKey={name}
                  type="linear"
                  stroke={`var(--series-${color})`}
                  strokeWidth={2}
                  // A single measurement between gaps would otherwise be invisible.
                  dot={({ key, cx, cy, index }) => {
                    const alone = rows[index]?.[name] != null && rows[index - 1]?.[name] == null && rows[index + 1]?.[name] == null;
                    return alone ? <circle key={key} cx={cx} cy={cy} r={3} fill={`var(--series-${color})`} /> : <g key={key} />;
                  }}
                  isAnimationActive={false}
                />
              ),
            )}
          </Chart>
        </ResponsiveContainer>
      </div>
    </figure>
  );
}
