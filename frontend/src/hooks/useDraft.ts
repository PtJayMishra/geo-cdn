import { useEffect, useState } from "react";
import { ApiError } from "@/api/client";

/** A copy of the settings to work on. It follows the server until somebody changes it. */
export function useDraft<T extends { version: number }>(saved: T | undefined) {
  const [draft, setDraft] = useState<T>();
  const [problems, setProblems] = useState<Record<string, string>>({});
  const [conflict, setConflict] = useState(false);
  const changed = draft !== undefined && saved !== undefined && JSON.stringify({ ...draft, version: 0 }) !== JSON.stringify({ ...saved, version: 0 });

  useEffect(() => {
    if (saved) setDraft((old) => (old && old.version === saved.version ? old : saved));
  }, [saved]);
  // Leaving the page would lose the changes.
  useEffect(() => {
    if (!changed) return;
    const warn = (event: BeforeUnloadEvent) => event.preventDefault();
    addEventListener("beforeunload", warn);
    return () => removeEventListener("beforeunload", warn);
  }, [changed]);

  return {
    draft,
    changed,
    problems,
    conflict,
    update: (part: Partial<T>) => setDraft((old) => old && { ...old, ...part }),
    reset: () => {
      setDraft(saved);
      setProblems({});
      setConflict(false);
    },
    /** For the rejection of a save. */
    failed: (error: unknown) => {
      if (!(error instanceof ApiError)) return;
      setProblems(error.fields);
      setConflict(error.status === 409);
    },
    succeeded: () => {
      setProblems({});
      setConflict(false);
    },
  };
}
