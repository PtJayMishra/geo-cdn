import { createContext, type ReactNode, useContext, useEffect, useMemo, useState } from "react";

export type Theme = "system" | "light" | "dark";
interface Themes {
  theme: Theme;
  setTheme: (theme: Theme) => void;
}

const ThemeContext = createContext<Themes>({ theme: "system", setTheme: () => {} });
const KEY = "cdn-theme";
const stored = (): Theme => {
  const value = localStorage.getItem(KEY);
  return value === "light" || value === "dark" ? value : "system";
};

export function ThemeProvider({ children }: { children: ReactNode }) {
  const [theme, setTheme] = useState<Theme>(stored);
  useEffect(() => {
    localStorage.setItem(KEY, theme);
    const system = matchMedia("(prefers-color-scheme: dark)");
    const apply = () =>
      document.documentElement.classList.toggle("dark", theme === "dark" || (theme === "system" && system.matches));
    apply();
    system.addEventListener("change", apply);
    return () => system.removeEventListener("change", apply);
  }, [theme]);
  return <ThemeContext value={useMemo(() => ({ theme, setTheme }), [theme])}>{children}</ThemeContext>;
}
export const useTheme = () => useContext(ThemeContext);
