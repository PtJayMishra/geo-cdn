import { useQueryClient } from "@tanstack/react-query";
import { createContext, type ReactNode, useCallback, useContext, useEffect, useMemo, useState } from "react";
import { ApiError, change, get, setSessionEndHandler } from "@/api/client";
import type { Me, Permission } from "@/types/api";

interface Auth {
  /** Undefined until the server has said who is logged in; null if nobody is. */
  me: Me | null | undefined;
  /** Set if the server could not be asked. */
  problem: string | null;
  can: (permission: Permission) => boolean;
  setMe: (me: Me | null) => void;
  reload: () => Promise<void>;
  logout: () => Promise<void>;
}

const AuthContext = createContext<Auth | null>(null);

export function AuthProvider({ children }: { children: ReactNode }) {
  const client = useQueryClient();
  const [me, setMeState] = useState<Me | null | undefined>(undefined);
  const [problem, setProblem] = useState<string | null>(null);

  const setMe = useCallback(
    (next: Me | null) => {
      // The next person must not see what the previous one was allowed to see.
      if (next === null) client.clear();
      setProblem(null);
      setMeState(next);
    },
    [client],
  );
  const reload = useCallback(async () => {
    try {
      setMe(await get<Me>("/auth/me"));
    } catch (error) {
      if (error instanceof ApiError && error.status === 401) setMe(null);
      else setProblem(error instanceof Error ? error.message : "Unknown problem");
    }
  }, [setMe]);

  useEffect(() => {
    setSessionEndHandler(() => setMe(null));
    void reload();
  }, [reload, setMe]);

  // A new token once in a while, so that a stolen one is not useful for long.
  const loggedIn = Boolean(me);
  useEffect(() => {
    if (!loggedIn) return;
    const timer = setInterval(() => void change("POST", "/auth/refresh").catch(() => reload()), 15 * 60_000);
    return () => clearInterval(timer);
  }, [loggedIn, reload]);

  const value = useMemo<Auth>(
    () => ({
      me,
      problem,
      setMe,
      reload,
      can: (permission) => me?.permissions.includes(permission) ?? false,
      logout: async () => {
        await change("POST", "/auth/logout").catch(() => {});  // The session may have ended already.
        setMe(null);
      },
    }),
    [me, problem, setMe, reload],
  );
  return <AuthContext value={value}>{children}</AuthContext>;
}

export function useAuth(): Auth {
  const auth = useContext(AuthContext);
  if (!auth) throw new Error("useAuth needs an AuthProvider");
  return auth;
}
