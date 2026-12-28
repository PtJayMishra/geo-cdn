import { Plus } from "lucide-react";
import { type FormEvent, useState } from "react";
import { ApiError } from "@/api/client";
import { DataTable } from "@/components/DataTable";
import { Panel, QueryView, Skeleton } from "@/components/layout";
import { Secret } from "@/components/Secret";
import { Button } from "@/components/ui/button";
import { ConfirmDialog, Dialog } from "@/components/ui/dialog";
import { Checkbox, Field, Input } from "@/components/ui/field";
import { useAuth } from "@/context/auth";
import { change, useApiKeys, useChange } from "@/hooks/queries";
import type { ApiKey, Permission } from "@/types/api";
import { ago, dateTime } from "@/utils/format";

export const RIGHTS: Record<Permission, string> = {
  "metrics.read": "See dashboard and analytics",
  "nodes.read": "See edges, origins and routing",
  "nodes.write": "Change edges and origins",
  "cache.read": "See the cache",
  "cache.purge": "Clear the cache",
  "config.read": "See the configuration",
  "config.write": "Change the configuration",
  "logs.read": "Read logs, with visitors' addresses",
  "users.manage": "Manage users",
  "audit.read": "Read the audit log",
};

export function KeysSection() {
  const keys = useApiKeys();
  const [creating, setCreating] = useState(false);
  const [revoking, setRevoking] = useState<ApiKey>();
  const revoke = useChange((key: ApiKey) => change("DELETE", `/api-keys/${key.id}`), { outdated: ["/api-keys"], done: (_, { name }) => `${name} is revoked` });
  return (
    <Panel flush title="API keys" description="For your own programs. Send one as “Authorization: Bearer …”." actions={<Button size="sm" onClick={() => setCreating(true)}><Plus aria-hidden />Create key</Button>}>
      <QueryView query={keys} skeleton={<Skeleton className="m-5" />} isEmpty={(list) => list.length === 0} empty="You have no API keys.">
        {(list) => (
          <DataTable
            label="API keys"
            rows={list}
            rowKey={(key) => key.id}
            columns={[
              { header: "Name", cell: (key) => <><span className="font-medium">{key.name}</span><span className="block text-muted">{key.prefix}…</span></> },
              { header: "May", className: "max-w-xs", cell: (key) => key.permissions.map((right) => RIGHTS[right]).join(", ") },
              { header: "Last used", cell: (key) => ago(key.last_used_at) },
              { header: "Expires", cell: (key) => (key.expires_at ? dateTime(key.expires_at) : "Never") },
              { header: "Actions", cell: (key) => <Button variant="ghost" size="sm" className="text-critical" onClick={() => setRevoking(key)}>Revoke</Button> },
            ]}
          />
        )}
      </QueryView>
      <Dialog open={creating} onClose={() => setCreating(false)} title="Create API key">
        <KeyForm onDone={() => setCreating(false)} />
      </Dialog>
      {revoking && <ConfirmDialog open onClose={() => setRevoking(undefined)} title={`Revoke ${revoking.name}?`} effect="Programs that use it are refused at once. This cannot be undone." action="Revoke" onConfirm={() => revoke.mutateAsync(revoking)} />}
    </Panel>
  );
}

function KeyForm({ onDone }: { onDone: () => void }) {
  const { me } = useAuth();
  const [rights, setRights] = useState<Permission[]>([]);
  const [problems, setProblems] = useState<Record<string, string>>({});
  const create = useChange((input: object) => change<{ key: ApiKey; secret: string }>("POST", "/api-keys", input), { outdated: ["/api-keys"], silent: true });
  const submit = async (event: FormEvent<HTMLFormElement>) => {
    event.preventDefault();
    const form = new FormData(event.currentTarget);
    const days = Number(form.get("days"));
    try {
      await create.mutateAsync({ name: form.get("name"), permissions: rights, expires_at: days ? new Date(Date.now() + days * 86_400_000).toISOString() : null });
    } catch (error) {
      if (error instanceof ApiError) setProblems(Object.keys(error.fields).length ? error.fields : { name: error.message });
    }
  };
  if (create.data) {
    return (
      <div className="grid gap-4">
        <p>Copy the key now. It is not shown again.</p>
        <Secret value={create.data.secret} label="API key" />
        <Button className="justify-self-end" onClick={onDone}>Done</Button>
      </div>
    );
  }
  return (
    <form className="grid gap-5" onSubmit={(event) => void submit(event)}>
      <Field label="Name" hint="What the key is for" error={problems.name}><Input name="name" maxLength={100} required /></Field>
      <fieldset>
        <legend className="mb-2 text-sm font-medium">What programs may do with it</legend>
        <div className="grid gap-2 sm:grid-cols-2">
          {me?.permissions.map((right) => <Checkbox key={right} label={RIGHTS[right]} checked={rights.includes(right)} onChange={(on) => setRights((old) => (on ? [...old, right] : old.filter((other) => other !== right)))} />)}
        </div>
        {problems.permissions && <p role="alert" className="mt-2 text-sm text-critical">Choose at least one.</p>}
      </fieldset>
      <Field label="Valid for (days)" hint="Empty: until it is revoked" error={problems.expires_at}><Input type="number" name="days" min={1} max={3650} className="max-w-40" /></Field>
      <Button type="submit" busy={create.isPending} className="justify-self-end">Create key</Button>
    </form>
  );
}
