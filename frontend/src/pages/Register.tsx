import { zodResolver } from "@hookform/resolvers/zod";
import { useForm } from "react-hook-form";
import { Link } from "react-router";
import { z } from "zod";
import { change } from "@/api/client";
import { Button } from "@/components/ui/button";
import { Field, Input } from "@/components/ui/field";
import { useAuth } from "@/context/auth";
import { AlreadyInside, useLoginOptions } from "@/pages/Login";
import type { Me } from "@/types/api";
import { showProblems } from "@/utils/forms";

const account = z.object({
  display_name: z.string().trim().min(1, "Enter your name").max(100),
  email: z.email("Enter a valid email address"),
  password: z.string().min(12, "Use at least 12 characters").max(256),
});

export default function Register() {
  const { me, setMe } = useAuth();
  const options = useLoginOptions();
  const { register, handleSubmit, setError, formState } = useForm({ resolver: zodResolver(account), defaultValues: { display_name: "", email: "", password: "" } });
  const { errors } = formState;
  if (me) return <AlreadyInside />;
  if (options.data && !options.data.registration) {
    return (
      <>
        <h1 className="text-3xl">Registration is off</h1>
        <p className="mt-3 text-muted">An administrator can create an account for you.</p>
        <Button asChild variant="outline" className="mt-6">
          <Link to="/login">Back to login</Link>
        </Button>
      </>
    );
  }
  const submit = handleSubmit(async (values) => {
    try {
      setMe(await change<Me>("POST", "/auth/register", values));
    } catch (error) {
      showProblems(error, setError, ["display_name", "email", "password"]);
    }
  });
  return (
    <>
      <h1 className="text-3xl">Create an account</h1>
      <p className="mt-2 text-muted">You can look at everything at first. An administrator can give you more rights.</p>
      <form className="mt-8 grid gap-5" onSubmit={submit} noValidate>
        <Field label="Your name" error={errors.display_name?.message}>
          <Input autoComplete="name" autoFocus {...register("display_name")} />
        </Field>
        <Field label="Email address" error={errors.email?.message}>
          <Input type="email" autoComplete="username" {...register("email")} />
        </Field>
        <Field label="Password" hint="At least 12 characters" error={errors.password?.message}>
          <Input type="password" autoComplete="new-password" {...register("password")} />
        </Field>
        <Button type="submit" busy={formState.isSubmitting}>
          Create account
        </Button>
      </form>
      <Link to="/login" className="mt-6 inline-block text-sm text-action underline underline-offset-2">
        Log in instead
      </Link>
    </>
  );
}
