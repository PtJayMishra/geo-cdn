import { zodResolver } from "@hookform/resolvers/zod";
import { Plus } from "lucide-react";
import { useState } from "react";
import { Controller, useForm } from "react-hook-form";
import { z } from "zod";
import { DataTable } from "@/components/DataTable";
import { Panel, QueryView, Skeleton } from "@/components/layout";
import { Secret } from "@/components/Secret";
import { Button } from "@/components/ui/button";
import { ConfirmDialog, Dialog } from "@/components/ui/dialog";
import { Field, Input, Select, Toggle } from "@/components/ui/field";
import { change, useChange, useRoles, useUsers } from "@/hooks/queries";
import { RIGHTS } from "@/pages/settings/Keys";
import type { User, UserInput } from "@/types/api";
import { ago, dateTime } from "@/utils/format";
import { showProblems } from "@/utils/forms";

interface Link {
  user: User;
  url: string;
  expires_at: string;
}

export function UsersSection() {
  const users = useUsers();
  const roles = useRoles();
  const [form, setForm] = useState<User | "new">();
  const [link, setLink] = useState<Link>();
  const [removing, setRemoving] = useState<User>();
  const reset = useChange((user: User) => change<Link>("POST", `/users/${user.id}/reset-link`), { outdated: [] });
  const remove = useChange((user: User) => change("DELETE", `/users/${user.id}`), { outdated: ["/users"], done: (_, { display_name }) => `${display_name} is deleted` });
  const editing = form === "new" ? undefined : form;
  return (
    <>
      <Panel flush title="Users" actions={<Button size="sm" onClick={() => setForm("new")}><Plus aria-hidden />Add user</Button>}>
        <QueryView query={users} skeleton={<Skeleton className="m-5" />}>
          {(list) => (
            <DataTable
              label="Users"
              rows={list}
              rowKey={(user) => user.id}
              columns={[
                { header: "User", cell: (user) => <><span className="font-medium">{user.display_name}</span><span className="block text-muted">{user.email}</span></> },
                { header: "Role", cell: (user) => <span className="capitalize">{user.role}</span> },
                { header: "Access", cell: (user) => (user.enabled ? "Active" : "Blocked") },
                { header: "Last login", cell: (user) => ago(user.last_login_at) },
                {
                  header: "Actions",
                  cell: (user) => (
                    <span className="flex flex-wrap gap-1">
                      <Button variant="ghost" size="sm" onClick={() => setForm(user)}>Change</Button>
                      <Button variant="ghost" size="sm" onClick={() => reset.mutate(user, { onSuccess: setLink })}>Password link</Button>
                      <Button variant="ghost" size="sm" className="text-critical" onClick={() => setRemoving(user)}>Delete</Button>
                    </span>
                  ),
                },
              ]}
            />
          )}
        </QueryView>
      </Panel>
      <Panel title="What the roles may do">
        <QueryView query={roles}>
          {(list) => (
            <dl className="grid gap-4 md:grid-cols-3">
              {list.map(({ name, permissions }) => (
                <div key={name}>
                  <dt className="font-semibold capitalize">{name}</dt>
                  <dd className="text-sm text-muted">{permissions.map((right) => RIGHTS[right]).join(", ")}</dd>
                </div>
              ))}
            </dl>
          )}
        </QueryView>
      </Panel>
      <Dialog open={form !== undefined} onClose={() => setForm(undefined)} title={editing ? `Change ${editing.display_name}` : "Add user"}>
        <UserForm user={editing} onDone={(created) => { setForm(undefined); setLink(created); }} />
      </Dialog>
      {link && (
        <Dialog open onClose={() => setLink(undefined)} title={`Password link for ${link.user.display_name}`} description={`Send it to ${link.user.email} in a safe way. It works once, until ${dateTime(link.expires_at)}.`}>
          <Secret value={link.url} label="Link" />
        </Dialog>
      )}
      {removing && <ConfirmDialog open onClose={() => setRemoving(undefined)} title={`Delete ${removing.display_name}?`} effect="The user is logged out at once, and their API keys stop working. What they did stays in the audit log." action="Delete" typed={removing.email} onConfirm={() => remove.mutateAsync(removing)} />}
    </>
  );
}

const schema = z.object({ email: z.email("Enter a valid email address"), display_name: z.string().trim().min(1, "Enter a name").max(100), role: z.enum(["admin", "operator", "viewer"]), enabled: z.boolean() });

function UserForm({ user, onDone }: { user?: User; onDone: (link?: Link) => void }) {
  const { register, control, handleSubmit, setError, formState } = useForm<UserInput>({ resolver: zodResolver(schema), defaultValues: user ? schema.parse(user) : { email: "", display_name: "", role: "viewer", enabled: true } });
  const { errors } = formState;
  const save = useChange((input: UserInput) => (user ? change("PUT", `/users/${user.id}`, input).then(() => undefined) : change<Link>("POST", "/users", input)), {
    outdated: ["/users"],
    done: (_, { display_name }) => (user ? `${display_name} is changed` : `${display_name} is added`),
    silent: true,
  });
  const submit = handleSubmit(async (values) => {
    try {
      onDone(await save.mutateAsync(values));
    } catch (error) {
      showProblems(error, setError, Object.keys(values));
    }
  });
  return (
    <form className="grid gap-4" onSubmit={submit} noValidate>
      <Field label="Name" error={errors.display_name?.message}><Input {...register("display_name")} /></Field>
      <Field label="Email address" error={errors.email?.message}><Input type="email" {...register("email")} /></Field>
      <Field label="Role" error={errors.role?.message}>
        <Select {...register("role")}><option value="viewer">Viewer</option><option value="operator">Operator</option><option value="admin">Admin</option></Select>
      </Field>
      <Controller control={control} name="enabled" render={({ field }) => <Toggle label="Can log in" checked={field.value} onChange={field.onChange} />} />
      <Button type="submit" busy={save.isPending} className="justify-self-end">{user ? "Save changes" : "Add user"}</Button>
    </form>
  );
}
