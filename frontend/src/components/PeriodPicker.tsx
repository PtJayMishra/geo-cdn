import { type FormEvent, useState } from "react";
import { Button } from "@/components/ui/button";
import { Dialog } from "@/components/ui/dialog";
import { Field, Input } from "@/components/ui/field";
import { PRESETS, type usePeriod } from "@/hooks/usePeriod";
import { cn } from "@/utils/cn";

/** For an input of type datetime-local, which wants local time without a zone. */
const local = (iso?: string) => {
  const date = iso ? new Date(iso) : new Date();
  return new Date(date.getTime() - date.getTimezoneOffset() * 60_000).toISOString().slice(0, 16);
};

export function PeriodPicker({ state }: { state: ReturnType<typeof usePeriod> }) {
  const [open, setOpen] = useState(false);
  const [problem, setProblem] = useState<string>();
  const submit = (event: FormEvent<HTMLFormElement>) => {
    event.preventDefault();
    const form = new FormData(event.currentTarget);
    const from = new Date(String(form.get("from")));
    const to = new Date(String(form.get("to")));
    if (!(from < to)) {
      setProblem("The end must be after the start.");
      return;
    }
    state.chooseCustom(from.toISOString(), to.toISOString());
    setProblem(undefined);
    setOpen(false);
  };
  return (
    <div role="group" aria-label="Period" className="flex flex-wrap rounded-lg border bg-panel p-0.5">
      {PRESETS.map(({ key, label }) => (
        <button
          key={key}
          type="button"
          aria-pressed={state.selected === key}
          onClick={() => state.choosePreset(key)}
          className={cn("rounded-md px-3 py-1 text-sm", state.selected === key ? "bg-action text-action-ink" : "hover:bg-raised")}
        >
          {label}
        </button>
      ))}
      <button
        type="button"
        aria-pressed={state.selected === "custom"}
        onClick={() => setOpen(true)}
        className={cn("rounded-md px-3 py-1 text-sm", state.selected === "custom" ? "bg-action text-action-ink" : "hover:bg-raised")}
      >
        Custom
      </button>
      <Dialog open={open} onClose={() => setOpen(false)} title="Choose a period">
        <form className="grid gap-4" onSubmit={submit}>
          <div className="grid gap-4 sm:grid-cols-2">
            <Field label="From">
              <Input type="datetime-local" name="from" required defaultValue={local(state.period.from)} />
            </Field>
            <Field label="To" error={problem}>
              <Input type="datetime-local" name="to" required defaultValue={local(state.period.to)} />
            </Field>
          </div>
          <Button type="submit" className="justify-self-end">
            Show period
          </Button>
        </form>
      </Dialog>
    </div>
  );
}
