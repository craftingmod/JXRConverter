import { existsSync } from "node:fs"
import path from "node:path"
import indexHtml from "./src/index.html"

const ROOT = import.meta.dir
const WASM_FILES = new Set(["index.mjs", "jxrc.mjs", "jxrc.wasm", "worker.mjs"])

const ISOLATION_HEADERS: Record<string, string> = {
  "Cross-Origin-Opener-Policy": "same-origin",
  "Cross-Origin-Embedder-Policy": "credentialless",
}

function resolveWasmDir(): string | null {
  const candidates = [
    process.env.JXRC_WASM_DIR,
    path.resolve(ROOT, "../build-wasm32/bindings/wasm"),
    path.resolve(ROOT, "../bindings/yuuka/wasm/dist/wasm32"),
  ].filter((dir): dir is string => Boolean(dir))

  for (const dir of candidates) {
    if (existsSync(path.join(dir, "jxrc.wasm")) && existsSync(path.join(dir, "worker.mjs"))) {
      return dir
    }
  }
  return null
}

function getMimeType(file: string): string {
  if (file.endsWith(".wasm")) return "application/wasm"
  if (file.endsWith(".mjs") || file.endsWith(".js")) return "text/javascript; charset=utf-8"
  return "application/octet-stream"
}

const wasmDir = resolveWasmDir()
if (!wasmDir) {
  console.warn(
    "Warning: wasm32 assets not found. Set JXRC_WASM_DIR or build the wasm32 preset first.",
  )
}

const server = Bun.serve({
  port: Number(process.env.PORT ?? 3000),
  routes: {
    "/": indexHtml,
  },
  async fetch(req) {
    const url = new URL(req.url)
    if (url.pathname.startsWith("/jxrc/") && wasmDir) {
      const file = url.pathname.slice("/jxrc/".length)
      if (WASM_FILES.has(file)) {
        const filePath = path.join(wasmDir, file)
        const blob = Bun.file(filePath)
        if (await blob.exists()) {
          return new Response(blob, {
            headers: {
              "Content-Type": getMimeType(file),
              "Cross-Origin-Resource-Policy": "same-origin",
              "Cache-Control": "no-store",
              ...ISOLATION_HEADERS,
            },
          })
        }
      }
      return new Response("Not Found", { status: 404, headers: ISOLATION_HEADERS })
    }

    return new Response("Not Found", { status: 404, headers: ISOLATION_HEADERS })
  },
  development: {
    hmr: true,
    console: true,
  },
})

console.log(`JXRConverter demo running at ${server.url}`)
if (wasmDir) {
  console.log(`Serving wasm32 assets from ${wasmDir}`)
}
