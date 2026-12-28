import type { ReactNode } from "react";
import { useSearchParams } from "react-router";
import { PageHeader } from "@/components/layout";
import { useAuth } from "@/context/auth";
import { AuditSection } from "@/pages/settings/Audit";
import { KeysSection } from "@/pages/settings/Keys";
import { ProfileSection } from "@/pages/settings/Profile";
import { SystemSection } from "@/pages/settings/System";
import { UsersSection } from "@/pages/settings/Users";
import { cn } from "@/utils/cn";

export default function Settings() {
  const { can } = useAuth();
  const [params, setParams] = useSearchParams();
  const sections: { key: string; label: string; content: ReactNode; shown: boolean }[] = [
    { key: "profile", label: "Your account", content: <ProfileSection />, shown: true },
    { key: "keys", label: "API keys", content: <KeysSection />, shown: true },
    { key: "users", label: "Users", content: <UsersSection />, shown: can("users.manage") },
    { key: "system", label: "System", content: <SystemSection />, shown: can("nodes.read") },
    { key: "audit", label: "Audit log", content: <AuditSection />, shown: can("audit.read") },
  ];
  const visible = sections.filter(({ shown }) => shown);
  const current = visible.find(({ key }) => key === params.get("section")) ?? visible[0]!;
  return (
    <>
      <PageHeader title="Settings" />
      <div className="grid items-start gap-6 lg:grid-cols-[12rem_minmax(0,1fr)]">
        <div role="group" aria-label="Section" className="flex flex-wrap gap-1 lg:flex-col">
          {visible.map(({ key, label }) => (
            <button key={key} type="button" aria-pressed={current.key === key} onClick={() => setParams({ section: key })} className={cn("rounded-md px-3 py-2 text-left text-sm", current.key === key ? "bg-panel font-semibold" : "text-muted hover:text-ink")}>
              {label}
            </button>
          ))}
        </div>
        <div className="grid min-w-0 gap-5">{current.content}</div>
      </div>
    </>
  );
}
