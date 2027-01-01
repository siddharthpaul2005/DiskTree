import { defineConfig } from "vitest/config";
import react from "@vitejs/plugin-react";
import pkg from "./package.json" with { type: "json" };

// Tauri expects a fixed dev port and serves the built files from dist/
export default defineConfig({
  plugins: [react()],
  clearScreen: false,
  define: { __APP_VERSION__: JSON.stringify(pkg.version) },
  // Don't watch the Rust build output: cargo locks those files while writing them
  server: { port: 1420, strictPort: true, host: "127.0.0.1", watch: { ignored: ["**/src-tauri/**"] } },
  build: {
    target: "es2022", outDir: "dist", sourcemap: false, chunkSizeWarningLimit: 800,
    // Two pages: the app, and the small always-on-top drive widget
    rollupOptions: { input: { main: "index.html", widget: "widget.html" } },
  },
  test: {
    environment: "jsdom",
    include: ["src/**/*.test.ts", "src/**/*.test.tsx"],
  },
});
