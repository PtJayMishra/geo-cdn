import { Activity, ChevronDown, Database, HardDrive, Layers, LogOut, Menu, Monitor, Moon, Network, ScrollText, Settings, SlidersHorizontal, Split, Sun, UserRound, WifiOff, X } from "lucide-react";
import { DropdownMenu } from "radix-ui";
import { Suspense, useEffect, useState } from "react";
import { Link, NavLink, Outlet, useLocation } from "react-router";
import { Skeleton } from "@/components/layout";
import { Button } from "@/components/ui/button";
import { useAuth } from "@/context/auth";
import { useLive } from "@/context/live";
import { type Theme, useTheme } from "@/context/theme";
import type { Permission } from "@/types/api";
import { cn } from "@/utils/cn";

const LINKS: { to: string; label: string; icon: typeof Activity; needs: Permission }[] = [
  { to: "/", label: "Overview", icon: Network, needs: "metrics.read" },
  { to: "/analytics", label: "Analytics", icon: Activity, needs: "metrics.read" },
  { to: "/edges", label: "Edges", icon: HardDrive, needs: "nodes.read" },
  { to: "/origins", label: "Origins", icon: Database, needs: "nodes.read" },
  { to: "/cache", label: "Cache", icon: Layers, needs: "cache.read" },
  { to: "/routing", label: "Load balancer", icon: Split, needs: "config.read" },
  { to: "/configuration", label: "Configuration", icon: SlidersHorizontal, needs: "config.read" },
  { to: "/logs", label: "Logs", icon: ScrollText, needs: "logs.read" },
];
const THEMES: { value: Theme; label: string; icon: typeof Sun }[] = [
  { value: "system", label: "Like the system", icon: Monitor },
  { value: "light", label: "Light", icon: Sun },
  { value: "dark", label: "Dark", icon: Moon },
];

export function AppLayout() {
  const [open, setOpen] = useState(false);
  const { pathname } = useLocation();
  useEffect(() => setOpen(false), [pathname]);
  return (
    <div className="min-h-dvh lg:grid lg:grid-cols-[14.5rem_minmax(0,1fr)]">
      <a href="#content" className="sr-only focus:not-sr-only focus:fixed focus:top-2 focus:left-2 focus:z-50 focus:rounded-md focus:bg-panel focus:p-3">
        Skip to content
      </a>
      <Sidebar open={open} />
      {open && <button type="button" aria-label="Close menu" className="fixed inset-0 z-20 bg-[#0b1426]/60 lg:hidden" onClick={() => setOpen(false)} />}
      <div className="min-w-0">
        <div className="sticky top-0 z-10 flex h-14 items-center gap-2 border-b bg-plane/95 px-4 lg:px-8">
          <Button variant="ghost" size="icon" className="lg:hidden" aria-label={open ? "Close menu" : "Open menu"} aria-expanded={open} onClick={() => setOpen(!open)}>
            {open ? <X /> : <Menu />}
          </Button>
          <LiveState />
          <div className="ml-auto flex items-center gap-1">
            <ThemeMenu />
            <UserMenu />
          </div>
        </div>
        <main id="content" className="mx-auto max-w-[90rem] p-4 lg:p-8">
          <Suspense fallback={<Skeleton className="h-96" />}>
            <Outlet />
          </Suspense>
        </main>
      </div>
    </div>
  );
}

function Sidebar({ open }: { open: boolean }) {
  const { can } = useAuth();
  return (
    <nav
      aria-label="Main"
      className={cn("fixed inset-y-0 left-0 z-30 flex w-60 flex-col bg-harbor text-white transition-transform lg:sticky lg:top-0 lg:h-dvh lg:w-auto lg:translate-x-0", !open && "max-lg:invisible max-lg:-translate-x-full")}
    >
      <Link to="/" className="flex h-14 items-center gap-2.5 border-b border-harbor-line px-5 font-semibold" style={{ fontStretch: "115%" }}>
        <img src="/favicon.svg" alt="" className="size-6" />
        CDN control
      </Link>
      <ul className="grid gap-0.5 p-3">
        {[...LINKS.filter(({ needs }) => can(needs)), { to: "/settings", label: "Settings", icon: Settings }].map(({ to, label, icon: Icon }) => (
          <li key={to}>
            <NavLink
              to={to}
              end={to === "/"}
              className={({ isActive }) => cn("flex items-center gap-3 rounded-md px-3 py-2 text-sm outline-offset-[-2px] focus-visible:outline-white", isActive ? "bg-white/15 font-semibold" : "text-[#c6d2ec] hover:bg-white/8 hover:text-white")}
            >
              <Icon className="size-4" aria-hidden />
              {label}
            </NavLink>
          </li>
        ))}
      </ul>
    </nav>
  );
}

/** Says something only if there is something to say. */
function LiveState() {
  const { state } = useLive();
  if (state !== "interrupted") return null;
  return (
    <span role="status" className="flex items-center gap-2 text-sm text-warning">
      <WifiOff className="size-4" aria-hidden />
      Live updates interrupted, refreshing every 10 seconds
    </span>
  );
}

const item = "flex cursor-pointer items-center gap-2.5 rounded px-2.5 py-1.5 text-sm outline-none data-[highlighted]:bg-raised [&_svg]:size-4";
const menu = "z-50 min-w-48 rounded-md border bg-panel p-1 shadow-lg";

function ThemeMenu() {
  const { theme, setTheme } = useTheme();
  const Current = THEMES.find(({ value }) => value === theme)?.icon ?? Monitor;
  return (
    <DropdownMenu.Root>
      <DropdownMenu.Trigger asChild>
        <Button variant="ghost" size="icon" aria-label="Theme">
          <Current />
        </Button>
      </DropdownMenu.Trigger>
      <DropdownMenu.Portal>
        <DropdownMenu.Content align="end" sideOffset={4} className={menu}>
          <DropdownMenu.RadioGroup value={theme} onValueChange={(value) => setTheme(value as Theme)}>
            {THEMES.map(({ value, label, icon: Icon }) => (
              <DropdownMenu.RadioItem key={value} value={value} className={cn(item, "data-[state=checked]:font-semibold")}>
                <Icon aria-hidden />
                {label}
              </DropdownMenu.RadioItem>
            ))}
          </DropdownMenu.RadioGroup>
        </DropdownMenu.Content>
      </DropdownMenu.Portal>
    </DropdownMenu.Root>
  );
}

function UserMenu() {
  const { me, logout } = useAuth();
  return (
    <DropdownMenu.Root>
      <DropdownMenu.Trigger asChild>
        <Button variant="ghost" className="max-w-56">
          <UserRound aria-hidden />
          <span className="truncate max-sm:sr-only">{me?.user.display_name}</span>
          <ChevronDown aria-hidden />
        </Button>
      </DropdownMenu.Trigger>
      <DropdownMenu.Portal>
        <DropdownMenu.Content align="end" sideOffset={4} className={menu}>
          <DropdownMenu.Label className="max-w-64 truncate px-2.5 py-1.5 text-sm text-muted">{me?.user.email}</DropdownMenu.Label>
          <DropdownMenu.Item asChild>
            <Link to="/settings" className={item}>
              <Settings aria-hidden />
              Settings
            </Link>
          </DropdownMenu.Item>
          <DropdownMenu.Item className={item} onSelect={() => void logout()}>
            <LogOut aria-hidden />
            Log out
          </DropdownMenu.Item>
        </DropdownMenu.Content>
      </DropdownMenu.Portal>
    </DropdownMenu.Root>
  );
}
