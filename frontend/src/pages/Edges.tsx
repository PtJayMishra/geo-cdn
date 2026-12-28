import { zodResolver } from "@hookform/resolvers/zod";
import { MoreHorizontal, Plus } from "lucide-react";
import { DropdownMenu } from "radix-ui";
import { useMemo, useState } from "react";
import { useForm } from "react-hook-form";
import { Link } from "react-router";
import { z } from "zod";
import { type Column, DataTable } from "@/components/DataTable";
import { PageHeader, Panel, QueryView } from "@/components/layout";
import { StateBadge } from "@/components/StateBadge";
import { Button } from "@/components/ui/button";
import { ConfirmDialog, Dialog } from "@/components/ui/dialog";
import { Field, Input, Select } from "@/components/ui/field";
import { useAuth } from "@/context/auth";
import { change, useChange, useEdges } from "@/hooks/queries";
import type { Edge, EdgeInput } from "@/types/api";
import { bytes, bytesPerSecond, milliseconds, percent, perSecond } from "@/utils/format";
import { showProblems } from "@/utils/forms";

const OUTDATED = ["/edges", "/dashboard/overview", "/loadbalancer", "/config", "/cache", "/system"];
const inputOf = ({ name, host, port, region, weight, desired_state }: Edge): EdgeInput => ({ name, host, port, region, weight, desired_state });

export default function Edges() {
  const { can } = useAuth();
  const edges = useEdges();
  const [search, setSearch] = useState("");
  const [state, setState] = useState("");
  const [form, setForm] = useState<Edge | "new">();
  const shown = useMemo(
    () => edges.data?.filter((edge) => (!state || edge.state === state) && `${edge.name} ${edge.host} ${edge.region}`.toLowerCase().includes(search.trim().toLowerCase())),
    [edges.data, search, state],
  );
  const columns: Column<Edge>[] = [
    {
      header: "Edge",
      cell: (edge) => (
        <>
          <Link className="font-medium text-action hover:underline" to={`/edges/${edge.id}`}>{edge.name}</Link>
          <span className="block text-muted">{edge.host}:{edge.port}{edge.region && `, ${edge.region}`}</span>
        </>
      ),
    },
    {
      header: "State",
      cell: (edge) => (
        <>
          <StateBadge state={edge.state} />
          {edge.reasons.map((reason) => <span key={reason} className="block max-w-72 text-muted">{reason}</span>)}
        </>
      ),
    },
    { header: "Requests", numeric: true, cell: (edge) => perSecond(edge.current?.requests_per_second) },
    { header: "Traffic", numeric: true, cell: (edge) => bytesPerSecond(edge.current?.sent_bytes_per_second) },
    { header: "Response, 95%", numeric: true, cell: (edge) => milliseconds(edge.current?.latency_p95_ms) },
    { header: "CPU", numeric: true, cell: (edge) => percent(edge.current?.cpu_percent) },
    { header: "Memory", numeric: true, cell: (edge) => bytes(edge.current?.memory_bytes) },
  ];
  if (can("nodes.write")) columns.push({ header: "Actions", cell: (edge) => <EdgeActions edge={edge} onEdit={() => setForm(edge)} /> });
  const editing = form === "new" ? undefined : form;
  return (
    <>
      <PageHeader title="Edges" description="Servers that answer visitors from their cache.">
        {can("nodes.write") && (
          <Button onClick={() => setForm("new")}>
            <Plus aria-hidden />
            Add edge
          </Button>
        )}
      </PageHeader>
      <Panel flush>
        <div className="flex flex-wrap gap-2 p-3">
          <Input type="search" aria-label="Search edges" placeholder="Search by name, address or region" className="max-w-xs" value={search} onChange={(event) => setSearch(event.target.value)} />
          <Select aria-label="State" className="w-44" value={state} onChange={(event) => setState(event.target.value)}>
            <option value="">All states</option>
            <option value="online">Online</option>
            <option value="degraded">Degraded</option>
            <option value="offline">Offline</option>
            <option value="maintenance">Maintenance</option>
            <option value="disabled">Disabled</option>
          </Select>
        </div>
        <QueryView query={{ ...edges, data: shown }} isEmpty={(list) => list.length === 0} empty={edges.data?.length ? "No edge matches." : "No edge yet. Add the first one to start delivering."}>
          {(list) => <DataTable label="Edges" rows={list} rowKey={(edge) => edge.id} columns={columns} />}
        </QueryView>
      </Panel>
      <Dialog
        open={form !== undefined}
        onClose={() => setForm(undefined)}
        title={editing ? `Change ${editing.name}` : "Add edge"}
        description={editing ? undefined : "Start the edge first. The admin token is sent to it, so only add your own servers."}
      >
        <EdgeForm edge={editing} onDone={() => setForm(undefined)} />
      </Dialog>
    </>
  );
}

type Pending = "enabled" | "disabled" | "maintenance" | "remove";
const itemClass = "cursor-pointer rounded px-2.5 py-1.5 text-sm outline-none data-[highlighted]:bg-raised";

export function EdgeActions({ edge, onEdit, onRemoved }: { edge: Edge; onEdit: () => void; onRemoved?: () => void }) {
  const [pending, setPending] = useState<Pending>();
  const setState = useChange((state: EdgeInput["desired_state"]) => change<Edge>("PUT", `/edges/${edge.id}`, { ...inputOf(edge), desired_state: state }), {
    outdated: OUTDATED,
    done: ({ name, desired_state }) => ({ enabled: `${name} is in service again`, disabled: `${name} is disabled`, maintenance: `${name} is in maintenance` })[desired_state],
  });
  const remove = useChange(() => change("DELETE", `/edges/${edge.id}`), { outdated: OUTDATED, done: `${edge.name} is removed` });
  const others = "Requests in progress are finished; new ones go to the other edges.";
  const questions: Record<Pending, { title: string; effect: string; action: string }> = {
    enabled: { title: `Put ${edge.name} into service?`, effect: "It gets new requests as soon as its health check succeeds.", action: "Enable" },
    disabled: { title: `Disable ${edge.name}?`, effect: others, action: "Disable" },
    maintenance: { title: `Put ${edge.name} into maintenance?`, effect: others, action: "Start maintenance" },
    remove: { title: `Remove ${edge.name}?`, effect: `${others} Its history is kept. The server itself keeps running.`, action: "Remove" },
  };
  const confirm = async () => {
    if (pending === "remove") {
      await remove.mutateAsync();
      onRemoved?.();
    } else if (pending) await setState.mutateAsync(pending);
  };
  return (
    <>
      <DropdownMenu.Root>
        <DropdownMenu.Trigger asChild>
          <Button variant="ghost" size="icon" aria-label={`Actions for ${edge.name}`}>
            <MoreHorizontal />
          </Button>
        </DropdownMenu.Trigger>
        <DropdownMenu.Portal>
          <DropdownMenu.Content align="end" className="z-30 min-w-44 rounded-md border bg-panel p-1 shadow-lg">
            <DropdownMenu.Item className={itemClass} onSelect={onEdit}>Change</DropdownMenu.Item>
            {(["enabled", "maintenance", "disabled"] as const).filter((state) => state !== edge.desired_state).map((state) => (
              <DropdownMenu.Item key={state} className={itemClass} onSelect={() => setPending(state)}>{questions[state].action}</DropdownMenu.Item>
            ))}
            <DropdownMenu.Item className={`${itemClass} text-critical`} onSelect={() => setPending("remove")}>Remove</DropdownMenu.Item>
          </DropdownMenu.Content>
        </DropdownMenu.Portal>
      </DropdownMenu.Root>
      {pending && (
        <ConfirmDialog open onClose={() => setPending(undefined)} {...questions[pending]} danger={pending !== "enabled"} typed={pending === "remove" ? edge.name : undefined} onConfirm={confirm} />
      )}
    </>
  );
}

const edgeSchema = z.object({
  name: z.string().trim().regex(/^[A-Za-z0-9._-]{1,64}$/, "Use letters, digits, dots, dashes and underscores"),
  host: z.string().trim().min(1, "Enter a host name or address"),
  port: z.number("Enter a number").int().min(1, "From 1 to 65535").max(65535, "From 1 to 65535"),
  region: z.string().trim().max(64, "At most 64 characters"),
  weight: z.number("Enter a number").int().min(1, "From 1 to 100").max(100, "From 1 to 100"),
  desired_state: z.enum(["enabled", "disabled", "maintenance"]),
});

export function EdgeForm({ edge, onDone }: { edge?: Edge; onDone: () => void }) {
  const { register, handleSubmit, setError, formState } = useForm<EdgeInput>({
    resolver: zodResolver(edgeSchema),
    defaultValues: edge ? inputOf(edge) : { name: "", host: "", port: 8081, region: "", weight: 1, desired_state: "enabled" },
  });
  const { errors } = formState;
  const save = useChange((input: EdgeInput) => (edge ? change<Edge>("PUT", `/edges/${edge.id}`, input) : change<Edge>("POST", "/edges", input)), {
    outdated: OUTDATED,
    done: ({ name }) => (edge ? `${name} is changed` : `${name} is added`),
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
  return (
    <form className="grid gap-4 sm:grid-cols-2" onSubmit={submit} noValidate>
      <Field label="Name" hint="Must equal the name in the edge's own configuration" error={errors.name?.message} className="sm:col-span-2"><Input {...register("name")} /></Field>
      <Field label="Host" error={errors.host?.message}><Input {...register("host")} /></Field>
      <Field label="Port" error={errors.port?.message}><Input type="number" {...register("port", { valueAsNumber: true })} /></Field>
      <Field label="Region" hint="For your own orientation" error={errors.region?.message}><Input {...register("region")} /></Field>
      <Field label="Weight" hint="Its share with weighted routing" error={errors.weight?.message}><Input type="number" {...register("weight", { valueAsNumber: true })} /></Field>
      <Field label="State" error={errors.desired_state?.message} className="sm:col-span-2">
        <Select {...register("desired_state")}>
          <option value="enabled">Enabled</option>
          <option value="maintenance">Maintenance</option>
          <option value="disabled">Disabled</option>
        </Select>
      </Field>
      <div className="flex justify-end gap-2 sm:col-span-2">
        <Button variant="outline" onClick={onDone}>Cancel</Button>
        <Button type="submit" busy={save.isPending}>{edge ? "Save changes" : "Add edge"}</Button>
      </div>
    </form>
  );
}
