import { zodResolver } from "@hookform/resolvers/zod";
import { useQuery } from "@tanstack/react-query";
import { useForm } from "react-hook-form";
import { Link, Navigate, useLocation } from "react-router";
import { z } from "zod";
import { ApiError, change, get } from "@/api/client";
import { Button } from "@/components/ui/button";
import { Field, Input } from "@/components/ui/field";
import { useAuth } from "@/context/auth";
import type { Me } from "@/types/api";
import { showProblems } from "@/utils/forms";

export const useLoginOptions = () =>
  useQuery({ queryKey: ["/auth/options"], queryFn: () => get<{ registration: boolean; password_mail: boolean }>("/auth/options") });

export function AlreadyInside() {
  const from = (useLocation().state as { from?: string } | null)?.from;
  return <Navigate to={from ?? "/"} replace />;
}

const credentials = z.object({ email: z.string().trim().min(1, "Enter your email address"), password: z.string().min(1, "Enter your password") });

export default function Login() {
  const { me, setMe } = useAuth();
  const options = useLoginOptions();
  const { register, handleSubmit, setError, formState } = useForm({ resolver: zodResolver(credentials), defaultValues: { email: "", password: "" } });
  if (me) return <AlreadyInside />;
  const submit = handleSubmit(async (values) => {
    try {
      setMe(await change<Me>("POST", "/auth/login", values));
    } catch (error) {
      if (error instanceof ApiError && (error.status === 401 || error.status === 429)) {
        setError("root", { message: error.status === 401 ? "Wrong email address or password." : "Too many failed logins. Try again in 15 minutes." });
      } else showProblems(error, setError, ["email", "password"]);
    }
  });
  return (
    <>
      <h1 className="text-3xl">Log in to CDN control</h1>
      <form className="mt-8 grid gap-5" onSubmit={submit} noValidate>
        <Field label="Email address" error={formState.errors.email?.message}>
          <Input type="email" autoComplete="username" autoFocus {...register("email")} />
        </Field>
        <Field label="Password" error={formState.errors.password?.message}>
          <Input type="password" autoComplete="current-password" {...register("password")} />
        </Field>
        {formState.errors.root && (
          <p role="alert" className="text-critical">
            {formState.errors.root.message}
          </p>
        )}
        <Button type="submit" busy={formState.isSubmitting}>
          Log in
        </Button>
      </form>
      <div className="mt-6 flex justify-between text-sm">
        <Link to="/forgot-password" className="text-action underline underline-offset-2">
          Forgot your password?
        </Link>
        {options.data?.registration && (
          <Link to="/register" className="text-action underline underline-offset-2">
            Create an account
          </Link>
        )}
      </div>
    </>
  );
}
