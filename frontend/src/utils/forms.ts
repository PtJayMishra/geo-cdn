import type { FieldValues, Path, UseFormSetError } from "react-hook-form";
import { toast } from "sonner";
import { ApiError } from "@/api/client";

/** Puts what the server has to say next to the fields it is about. */
export function showProblems<T extends FieldValues>(error: unknown, setError: UseFormSetError<T>, fields: string[]) {
  if (!(error instanceof ApiError)) throw error;
  const known = Object.entries(error.fields).filter(([field]) => fields.includes(field));
  for (const [field, message] of known) setError(field as Path<T>, { message: message.charAt(0).toUpperCase() + message.slice(1) });
  if (known.length === 0) toast.error(error.message);
}
