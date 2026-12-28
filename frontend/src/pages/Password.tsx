import { zodResolver } from "@hookform/resolvers/zod";
import { type FormEvent, useState } from "react";
import { useForm } from "react-hook-form";
import { Link, useLocation, useNavigate } from "react-router";
import { toast } from "sonner";
import { z } from "zod";
import { ApiError, change } from "@/api/client";
import { Skeleton } from "@/components/layout";
import { Button } from "@/components/ui/button";
import { Field, Input } from "@/components/ui/field";
import { useLoginOptions } from "@/pages/Login";
import { showProblems } from "@/utils/forms";

const Back = () => (
  <Link to="/login" className="mt-6 inline-block text-sm text-action underline underline-offset-2">
    Back to login
  </Link>
);

export function ForgotPassword() {
  const options = useLoginOptions();
  const [sent, setSent] = useState(false);
  const submit = async (event: FormEvent<HTMLFormElement>) => {
    event.preventDefault();
    try {
      await change("POST", "/auth/password/forgot", { email: String(new FormData(event.currentTarget).get("email")) });
      setSent(true);
    } catch (error) {
      toast.error(error instanceof Error ? error.message : "That did not work.");
    }
  };
  return (
    <>
      <h1 className="text-3xl">Forgot your password?</h1>
      {!options.data ? (
        <Skeleton className="mt-6" />
      ) : sent ? (
        <p className="mt-3">If there is an account with this address, a link is on its way.</p>
      ) : options.data.password_mail ? (
        <form className="mt-8 grid gap-5" onSubmit={submit}>
          <Field label="Email address">
            <Input type="email" name="email" required autoComplete="username" />
          </Field>
          <Button type="submit">Send link</Button>
        </form>
      ) : (
        <p className="mt-3 text-muted">
          This installation cannot send email. Ask an administrator for a link: they find it under Settings, Users, next to your name.
        </p>
      )}
      <Back />
    </>
  );
}

const passwords = z
  .object({ password: z.string().min(12, "Use at least 12 characters").max(256), again: z.string() })
  .refine((values) => values.password === values.again, { path: ["again"], message: "The passwords are different" });

export function ResetPassword() {
  // After "#", so that it is never sent to a server with the address.
  const token = useLocation().hash.slice(1);
  const navigate = useNavigate();
  const [problem, setProblem] = useState(token ? "" : "This link is not complete.");
  const { register, handleSubmit, setError, formState } = useForm({ resolver: zodResolver(passwords), defaultValues: { password: "", again: "" } });
  const submit = handleSubmit(async ({ password }) => {
    try {
      await change("POST", "/auth/password/reset", { token, new: password });
      toast.success("Password saved. You can log in now.");
      await navigate("/login", { replace: true });
    } catch (error) {
      if (error instanceof ApiError && error.fields.token) setProblem("This link has expired or was used already. Ask for a new one.");
      else showProblems(error, setError, []);
    }
  });
  return (
    <>
      <h1 className="text-3xl">Choose a password</h1>
      {problem ? (
        <p role="alert" className="mt-3 text-critical">
          {problem}
        </p>
      ) : (
        <form className="mt-8 grid gap-5" onSubmit={submit} noValidate>
          <Field label="New password" hint="At least 12 characters" error={formState.errors.password?.message}>
            <Input type="password" autoComplete="new-password" autoFocus {...register("password")} />
          </Field>
          <Field label="The same again" error={formState.errors.again?.message}>
            <Input type="password" autoComplete="new-password" {...register("again")} />
          </Field>
          <Button type="submit" busy={formState.isSubmitting}>
            Save password
          </Button>
        </form>
      )}
      <Back />
    </>
  );
}
