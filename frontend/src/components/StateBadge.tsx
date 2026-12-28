import { CircleAlert, CircleCheck, CircleX, CirclePause, Wrench } from "lucide-react";
import type { NodeState } from "@/types/api";
import { cn } from "@/utils/cn";

const LOOKS = {
  online: { label: "Online", icon: CircleCheck, className: "text-good" },
  degraded: { label: "Degraded", icon: CircleAlert, className: "text-warning" },
  offline: { label: "Offline", icon: CircleX, className: "text-critical" },
  maintenance: { label: "Maintenance", icon: Wrench, className: "text-muted" },
  disabled: { label: "Disabled", icon: CirclePause, className: "text-muted" },
} as const;

/** Always with an icon and a word: colour alone does not reach everybody. */
export function StateBadge({ state, className }: { state: NodeState; className?: string }) {
  const { label, icon: Icon, className: color } = LOOKS[state];
  return (
    <span className={cn("inline-flex items-center gap-1.5 font-medium whitespace-nowrap", color, className)}>
      <Icon className="size-4 shrink-0" aria-hidden />
      {label}
    </span>
  );
}
