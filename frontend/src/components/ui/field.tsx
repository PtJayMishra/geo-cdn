import { Checkbox as RadixCheckbox, Switch as RadixSwitch } from "radix-ui";
import { Check } from "lucide-react";
import { cloneElement, type ComponentProps, type ReactElement, type ReactNode, useId } from "react";
import { cn } from "@/utils/cn";

const box =
  "h-9 w-full rounded-md border bg-panel px-3 text-sm placeholder:text-muted/70 aria-invalid:border-critical disabled:opacity-60";

export const Input = ({ className, ...props }: ComponentProps<"input">) => <input className={cn(box, className)} {...props} />;
export const Select = ({ className, ...props }: ComponentProps<"select">) => (
  <select className={cn(box, "pr-8", className)} {...props} />
);

interface FieldProps {
  label: string;
  hint?: ReactNode;
  error?: string;
  className?: string;
  children: ReactElement<{ id?: string; "aria-invalid"?: boolean; "aria-describedby"?: string }>;
}

/** A label, one control, and what there is to say about it. */
export function Field({ label, hint, error, className, children }: FieldProps) {
  const id = useId();
  const note = error ?? hint;
  return (
    <div className={cn("grid content-start gap-1.5", className)}>
      <label htmlFor={id} className="text-sm font-medium">
        {label}
      </label>
      {cloneElement(children, { id, "aria-invalid": Boolean(error), "aria-describedby": note ? `${id}-note` : undefined })}
      {note && (
        <p id={`${id}-note`} role={error ? "alert" : undefined} className={cn("text-sm", error ? "text-critical" : "text-muted")}>
          {note}
        </p>
      )}
    </div>
  );
}

interface ToggleProps {
  label: string;
  hint?: ReactNode;
  checked: boolean;
  onChange: (checked: boolean) => void;
  disabled?: boolean;
}

export function Toggle({ label, hint, checked, onChange, disabled }: ToggleProps) {
  const id = useId();
  return (
    <div className="flex items-start gap-3">
      <RadixSwitch.Root
        id={id}
        checked={checked}
        onCheckedChange={onChange}
        disabled={disabled}
        className="mt-0.5 h-5 w-9 shrink-0 rounded-full border border-muted/50 bg-raised p-px transition-colors disabled:opacity-60 data-[state=checked]:border-action data-[state=checked]:bg-action"
      >
        <RadixSwitch.Thumb className="block size-4 rounded-full bg-muted transition-transform data-[state=checked]:translate-x-4 data-[state=checked]:bg-action-ink" />
      </RadixSwitch.Root>
      <div>
        <label htmlFor={id} className="text-sm font-medium">
          {label}
        </label>
        {hint && <p className="text-sm text-muted">{hint}</p>}
      </div>
    </div>
  );
}

export function Checkbox({ label, checked, onChange, disabled }: ToggleProps) {
  const id = useId();
  return (
    <div className="flex items-center gap-2">
      <RadixCheckbox.Root
        id={id}
        checked={checked}
        onCheckedChange={(value) => onChange(value === true)}
        disabled={disabled}
        className="grid size-4.5 shrink-0 place-items-center rounded border border-muted/60 bg-panel disabled:opacity-60 data-[state=checked]:border-action data-[state=checked]:bg-action"
      >
        <RadixCheckbox.Indicator>
          <Check className="size-3.5 text-action-ink" strokeWidth={3} aria-hidden />
        </RadixCheckbox.Indicator>
      </RadixCheckbox.Root>
      <label htmlFor={id} className="text-sm">
        {label}
      </label>
    </div>
  );
}
