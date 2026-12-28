import { zodResolver } from "@hookform/resolvers/zod";
import { Plus } from "lucide-react";
import { useState } from "react";
import { Controller, useForm } from "react-hook-form";
import { z } from "zod";
import { type Column, DataTable } from "@/components/DataTable";
import { PageHeader, Panel, QueryView } from "@/components/layout";
import { StateBadge } from "@/components/StateBadge";
import { Button } from "@/components/ui/button";
import { ConfirmDialog, Dialog } from "@/components/ui/dialog";
import { Field, Input, Toggle } from "@/components/ui/field";
import { useAuth } from "@/context/auth";
import { change, useChange, useOrigins } from "@/hooks/queries";
import type { Origin, OriginInput } from "@/types/api";
import { count, milliseconds } from "@/utils/format";
import { showProblems } from "@/utils/forms";

const OUTDATED = ["/origins", "/dashboard/overview", "/config", "/system", "/cache/config", "/loadbalancer/config"];
interface TestResult {
  reachable: boolean;
  status: number | null;
  duration_ms: number;
  error: string | null;
}

export default function Origins() {
  const { can } = useAuth();
  const origins = useOrigins();
  const [form, setForm] = useState<Origin | "new">();
  const [removing, setRemoving] = useState<Origin>();
  const [results, setResults] = useState<Record<number, TestResult>>({});
  const test = useChange((origin: Origin) => change<TestResult>("POST", `/origins/${origin.id}/test`), { outdated: [] });
  const remove = useChange((origin: Origin) => change("DELETE", `/origins/${origin.id}`), {
    outdated: OUTDATED,
    done: (_, { name }) => `${name} is removed`,
  });
  const runTest = (origin: Origin) => test.mutate(origin, { onSuccess: (result) => setResults((old) => ({ ...old, [origin.id]: result })) });

  const columns: Column<Origin>[] = [
    { header: "Order", numeric: true, className: "w-16", cell: (origin) => origin.priority },
    {
      header: "Origin",
      cell: (origin) => (
        <>
          <span className="font-medium">{origin.name}</span>
          <span className="block text-muted">{origin.host}:{origin.port}</span>
        </>
      ),
    },
    { header: "State", cell: (origin) => <StateBadge state={origin.state} /> },
    { header: "Requests, last hour", numeric: true, cell: (origin) => count(origin.requests_last_hour) },
    { header: "Failed", numeric: true, cell: (origin) => count(origin.failures_last_hour) },
    { header: "Give up after", numeric: true, cell: (origin) => milliseconds(origin.read_timeout_ms) },
  ];
  if (can("nodes.write")) {
    columns.push({
      header: "Actions",
      cell: (origin) => {
        const result = results[origin.id];
        return (
          <>
            <span className="flex flex-wrap gap-1">
              <Button variant="outline" size="sm" busy={test.isPending && test.variables?.id === origin.id} onClick={() => runTest(origin)}>Test</Button>
              <Button variant="ghost" size="sm" onClick={() => setForm(origin)}>Change</Button>
              <Button variant="ghost" size="sm" className="text-critical" onClick={() => setRemoving(origin)}>Remove</Button>
            </span>
            {result && (
              <span role="status" className={`mt-1 block ${result.reachable ? "text-good" : "text-critical"}`}>
                {result.reachable ? `Answered with ${result.status} in ${milliseconds(result.duration_ms)}` : `No answer: ${result.error}`}
              </span>
            )}
          </>
        );
      },
    });
  }
  const editing = form === "new" ? undefined : form;
  return (
    <>
      <PageHeader title="Origins" description="Where edges fetch what they do not have. They use the first that works, in the order below.">
        {can("nodes.write") && (
          <Button onClick={() => setForm("new")}>
            <Plus aria-hidden />
            Add origin
          </Button>
        )}
      </PageHeader>
      <Panel flush className="pt-1">
        <QueryView query={origins} isEmpty={(list) => list.length === 0} empty="No origin yet. Edges need one to fetch content from.">
          {(list) => <DataTable label="Origins" rows={list} rowKey={(origin) => origin.id} columns={columns} />}
        </QueryView>
      </Panel>
      <Dialog open={form !== undefined} onClose={() => setForm(undefined)} title={editing ? `Change ${editing.name}` : "Add origin"}>
        <OriginForm origin={editing} onDone={() => setForm(undefined)} />
      </Dialog>
      {removing && (
        <ConfirmDialog
          open
          onClose={() => setRemoving(undefined)}
          title={`Remove ${removing.name}?`}
          effect="Edges stop fetching from it at once and use the next origin."
          action="Remove"
          typed={removing.name}
          onConfirm={() => remove.mutateAsync(removing)}
        />
      )}
    </>
  );
}

const timeout = z.number("Enter a number").int().min(1, "At least 1").max(3_600_000, "At most one hour");
const originSchema = z.object({
  name: z.string().trim().regex(/^[A-Za-z0-9._-]{1,64}$/, "Use letters, digits, dots, dashes and underscores"),
  host: z.string().trim().min(1, "Enter a host name or address"),
  port: z.number("Enter a number").int().min(1, "From 1 to 65535").max(65535, "From 1 to 65535"),
  priority: z.number("Enter a number").int().min(0, "From 0 to 1000").max(1000, "From 0 to 1000"),
  enabled: z.boolean(),
  connect_timeout_ms: timeout,
  read_timeout_ms: timeout,
  stale_if_error_ms: timeout,
});

function OriginForm({ origin, onDone }: { origin?: Origin; onDone: () => void }) {
  const { register, control, handleSubmit, setError, formState } = useForm<OriginInput>({
    resolver: zodResolver(originSchema),
    // Parsing leaves out what is not part of the form, such as the state.
    defaultValues: origin
      ? originSchema.parse(origin)
      : { name: "", host: "", port: 80, priority: 100, enabled: true, connect_timeout_ms: 3000, read_timeout_ms: 15_000, stale_if_error_ms: 3_600_000 },
  });
  const { errors } = formState;
  const save = useChange((input: OriginInput) => (origin ? change<Origin>("PUT", `/origins/${origin.id}`, input) : change<Origin>("POST", "/origins", input)), {
    outdated: OUTDATED,
    done: ({ name }) => (origin ? `${name} is changed` : `${name} is added`),
    silent: true,
  });
  const submit = handleSubmit(async (values) => {
    try {
      await save.mutateAsync(values);
      onDone();
    } catch (error) {
      showProblems(error, setError, Object.keys(values));
    }
  });
  const number = { valueAsNumber: true } as const;
  return (
    <form className="grid gap-4 sm:grid-cols-2" onSubmit={submit} noValidate>
      <Field label="Name" error={errors.name?.message}><Input {...register("name")} /></Field>
      <Field label="Order" hint="The lowest is used first" error={errors.priority?.message}><Input type="number" {...register("priority", number)} /></Field>
      <Field label="Host" error={errors.host?.message}><Input {...register("host")} /></Field>
      <Field label="Port" error={errors.port?.message}><Input type="number" {...register("port", number)} /></Field>
      <Field label="Connect within (ms)" error={errors.connect_timeout_ms?.message}><Input type="number" {...register("connect_timeout_ms", number)} /></Field>
      <Field label="Answer within (ms)" error={errors.read_timeout_ms?.message}><Input type="number" {...register("read_timeout_ms", number)} /></Field>
      <Field label="If no origin answers, use expired copies for (ms)" hint="The value of the first origin counts" error={errors.stale_if_error_ms?.message} className="sm:col-span-2">
        <Input type="number" {...register("stale_if_error_ms", number)} />
      </Field>
      <div className="sm:col-span-2">
        <Controller control={control} name="enabled" render={({ field }) => <Toggle label="Enabled" checked={field.value} onChange={field.onChange} />} />
      </div>
      <div className="flex justify-end gap-2 sm:col-span-2">
        <Button variant="outline" onClick={onDone}>Cancel</Button>
        <Button type="submit" busy={save.isPending}>{origin ? "Save changes" : "Add origin"}</Button>
      </div>
    </form>
  );
}
