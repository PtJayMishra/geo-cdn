import path from "node:path";
import tailwindcss from "@tailwindcss/vite";
import react from "@vitejs/plugin-react";
import { defineConfig } from "vitest/config";

export default defineConfig({
  plugins: [react(), tailwindcss()],
  resolve: { alias: { "@": path.resolve(import.meta.dirname, "src") } },
  // While developing, requests go on to the running platform, whose certificate is
  // usually self-signed.
  server: {
    proxy: {
      "/api": { target: process.env.API_URL ?? "https://localhost:8090", secure: false, ws: true },
    },
  },
  build: {
    rollupOptions: { output: { manualChunks: (id) => (/recharts|d3-/.test(id) ? "charts" : undefined) } },
  },
  test: { testTimeout: 15_000, environment: "jsdom", globals: true, setupFiles: "src/test/setup.ts" },
});
