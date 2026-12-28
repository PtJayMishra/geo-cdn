import { Copy } from "lucide-react";
import { toast } from "sonner";
import { Button } from "@/components/ui/button";

/** Something that is shown only once. */
export function Secret({ value, label }: { value: string; label: string }) {
  const copy = async () => {
    try {
      await navigator.clipboard.writeText(value);
      toast.success("Copied");
    } catch {
      toast.error("Your browser does not allow copying. Select the text instead.");
    }
  };
  return (
    <div className="flex items-center gap-2 rounded-md bg-raised p-2 pl-3">
      <code aria-label={label} className="min-w-0 flex-1 text-sm break-all select-all">{value}</code>
      <Button variant="outline" size="sm" onClick={() => void copy()}><Copy aria-hidden />Copy</Button>
    </div>
  );
}
