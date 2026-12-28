import { zodResolver } from "@hookform/resolvers/zod";
import { useState } from "react";
import { useForm } from "react-hook-form";
import { toast } from "sonner";
import { z } from "zod";
import { change } from "@/api/client";
import { Panel } from "@/components/layout";
import { Button } from "@/components/ui/button";
import { Field, Input, Toggle } from "@/components/ui/field";
import { useAuth } from "@/context/auth";
import { useTheme } from "@/context/theme";
import type { Me } from "@/types/api";
import { showProblems } from "@/utils/forms";

export function ProfileSection() {
  const { me, setMe } = useAuth();
  const { theme } = useTheme();
  const [name, setName] = useState(me?.user.display_name ?? "");
  const [preferences, setPreferences] = useState(me!.preferences);
  const [busy, setBusy] = useState(false);
  const save = async () => {
    setBusy(true);
    try {
      setMe(await change<Me>("PUT", "/auth/me", { display_name: name, preferences: { ...preferences, theme } }));
      toast.success("Your account is changed");
    } catch (error) {
      toast.error(error instanceof Error ? error.message : "That did not work.");
    } finally {
      setBusy(false);
    }
  };
  const notify = (key: "notify_node_failure" | "notify_origin_failure" | "notify_error_rate", label: string) => (
    <Toggle label={label} checked={preferences[key]} onChange={(on) => setPreferences((old) => ({ ...old, [key]: on }))} />
  );
  return (
    <>
      <Panel title="Your account" description={`${me?.user.email}, ${me?.user.role}`}>
        <form className="grid max-w-md gap-5" onSubmit={(event) => { event.preventDefault(); void save(); }}>
          <Field label="Your name"><Input value={name} maxLength={100} required onChange={(event) => setName(event.target.value)} /></Field>
          <fieldset className="grid gap-3">
            <legend className="mb-2 text-sm font-medium">Tell me, while the dashboard is open, when</legend>
            {notify("notify_node_failure", "a server fails or comes back")}
            {notify("notify_origin_failure", "an origin has problems")}
            {notify("notify_error_rate", "more than 5% of the answers are errors")}
          </fieldset>
          <Button type="submit" busy={busy} className="justify-self-start">Save changes</Button>
        </form>
      </Panel>
      <PasswordPanel />
    </>
  );
}

const passwords = z
  .object({ current: z.string().min(1, "Enter your current password"), new: z.string().min(12, "Use at least 12 characters").max(256), again: z.string() })
  .refine((values) => values.new === values.again, { path: ["again"], message: "The passwords are different" });

function PasswordPanel() {
  const { register, handleSubmit, setError, reset, formState } = useForm({ resolver: zodResolver(passwords), defaultValues: { current: "", new: "", again: "" } });
  const { errors } = formState;
  const submit = handleSubmit(async (values) => {
    try {
      await change("PUT", "/auth/password", { current: values.current, new: values.new });
      reset();
      toast.success("Password changed. You are logged out everywhere else.");
    } catch (error) {
      showProblems(error, setError, ["current", "new"]);
    }
  });
  return (
    <Panel title="Password" description="Changing it ends all your other sessions.">
      <form className="grid max-w-md gap-4" onSubmit={submit} noValidate>
        <Field label="Current password" error={errors.current?.message}><Input type="password" autoComplete="current-password" {...register("current")} /></Field>
        <Field label="New password" hint="At least 12 characters" error={errors.new?.message}><Input type="password" autoComplete="new-password" {...register("new")} /></Field>
        <Field label="The same again" error={errors.again?.message}><Input type="password" autoComplete="new-password" {...register("again")} /></Field>
        <Button type="submit" busy={formState.isSubmitting} className="justify-self-start">Change password</Button>
      </form>
    </Panel>
  );
}
