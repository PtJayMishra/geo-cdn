import "@/index.css";
import { QueryClient, QueryClientProvider } from "@tanstack/react-query";
import { StrictMode } from "react";
import { createRoot } from "react-dom/client";
import { BrowserRouter } from "react-router";
import { Toaster } from "sonner";
import { ApiError } from "@/api/client";
import { App } from "@/App";
import { AuthProvider } from "@/context/auth";
import { LiveProvider } from "@/context/live";
import { ThemeProvider } from "@/context/theme";

const client = new QueryClient({
  defaultOptions: {
    queries: {
      staleTime: 2000,
      gcTime: 60_000,
      // Asking again does not help if the server has understood and refused.
      retry: (failures, error) => failures < 2 && !(error instanceof ApiError && error.status >= 400 && error.status < 500),
    },
  },
});

createRoot(document.getElementById("root")!).render(
  <StrictMode>
    <QueryClientProvider client={client}>
      <ThemeProvider>
        <BrowserRouter>
          <AuthProvider>
            <LiveProvider>
              <App />
            </LiveProvider>
          </AuthProvider>
        </BrowserRouter>
        <Toaster position="bottom-right" toastOptions={{ style: { background: "var(--panel)", color: "var(--ink)", borderColor: "var(--line)" } }} />
      </ThemeProvider>
    </QueryClientProvider>
  </StrictMode>,
);
