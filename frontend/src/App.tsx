import { lazy, type ReactNode, Suspense } from "react";
import { Link, Navigate, Route, Routes, useLocation } from "react-router";
import { PageHeader, Problem, Skeleton } from "@/components/layout";
import { Button } from "@/components/ui/button";
import { useAuth } from "@/context/auth";
import { AppLayout } from "@/layouts/AppLayout";
import { AuthLayout } from "@/layouts/AuthLayout";
import { ApiError } from "@/api/client";
import Login from "@/pages/Login";
import type { Permission } from "@/types/api";

const Overview = lazy(() => import("@/pages/Overview"));
const Analytics = lazy(() => import("@/pages/Analytics"));
const Edges = lazy(() => import("@/pages/Edges"));
const EdgeDetail = lazy(() => import("@/pages/EdgeDetail"));
const Origins = lazy(() => import("@/pages/Origins"));
const Cache = lazy(() => import("@/pages/Cache"));
const Routing = lazy(() => import("@/pages/Routing"));
const Configuration = lazy(() => import("@/pages/Configuration"));
const Logs = lazy(() => import("@/pages/Logs"));
const Settings = lazy(() => import("@/pages/Settings"));
const Register = lazy(() => import("@/pages/Register"));
const ForgotPassword = lazy(() => import("@/pages/Password").then((page) => ({ default: page.ForgotPassword })));
const ResetPassword = lazy(() => import("@/pages/Password").then((page) => ({ default: page.ResetPassword })));

/** Pages for people who are logged in. The server checks every request as well. */
function LoggedIn({ children }: { children: ReactNode }) {
  const { me, problem, reload } = useAuth();
  const { pathname, search } = useLocation();
  if (me === undefined) {
    return (
      <main className="mx-auto mt-24 max-w-xl p-4">
        {problem ? <Problem error={new ApiError(problem, 0)} retry={() => void reload()} /> : <Skeleton />}
      </main>
    );
  }
  return me === null ? <Navigate to="/login" replace state={{ from: pathname + search }} /> : children;
}

function Needs({ permission, children }: { permission: Permission; children: ReactNode }) {
  const { can } = useAuth();
  return can(permission) ? children : <PageHeader title="Not for your role" description="You do not have the right to see this page. An administrator can give it to you." />;
}

const page = (permission: Permission, content: ReactNode) => <Needs permission={permission}>{content}</Needs>;

export function App() {
  return (
    <Suspense fallback={<Skeleton className="m-8" />}>
      <Routes>
        <Route element={<AuthLayout />}>
          <Route path="/login" element={<Login />} />
          <Route path="/register" element={<Register />} />
          <Route path="/forgot-password" element={<ForgotPassword />} />
          <Route path="/reset-password" element={<ResetPassword />} />
        </Route>
        <Route element={<LoggedIn><AppLayout /></LoggedIn>}>
          <Route index element={page("metrics.read", <Overview />)} />
          <Route path="/analytics" element={page("metrics.read", <Analytics />)} />
          <Route path="/edges" element={page("nodes.read", <Edges />)} />
          <Route path="/edges/:id" element={page("nodes.read", <EdgeDetail />)} />
          <Route path="/origins" element={page("nodes.read", <Origins />)} />
          <Route path="/cache" element={page("cache.read", <Cache />)} />
          <Route path="/routing" element={page("config.read", <Routing />)} />
          <Route path="/configuration" element={page("config.read", <Configuration />)} />
          <Route path="/logs" element={page("logs.read", <Logs />)} />
          <Route path="/settings" element={<Settings />} />
          <Route
            path="*"
            element={
              <PageHeader title="There is no page here" description="The address may be mistyped, or the page has moved.">
                <Button asChild><Link to="/">Go to the overview</Link></Button>
              </PageHeader>
            }
          />
        </Route>
      </Routes>
    </Suspense>
  );
}
