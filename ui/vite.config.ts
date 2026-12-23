import { defineConfig } from "vitest/config";
import react from "@vitejs/plugin-react";
import { readFileSync } from "node:fs";

const pkg = JSON.parse(readFileSync(new URL("./package.json", import.meta.url), "utf8")) as { version: string };

// `npm run dev` proxies /api to a running repoctlws (default 127.0.0.1:8080).
const api = process.env.REPOCTLWS_URL ?? "http://127.0.0.1:8080";

export default defineConfig({
  plugins: [react()],
  // shown in the sidebar next to the repoctld / repoctlws versions
  define: { __UI_VERSION__: JSON.stringify(pkg.version) },
  base: "/",
  server: { proxy: { "/api": { target: api, changeOrigin: false } } },
  build: { outDir: "dist", sourcemap: false, chunkSizeWarningLimit: 800 },
  test: { environment: "node" },
});
