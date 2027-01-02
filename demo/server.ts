import { existsSync } from "node:fs"
import path from "node:path"

const ROOT = import.meta.dir
const WASM_FILES = new Set([
  "index.mjs",
  "jxrc.mjs",
  "jxrc.wasm",
  "jxrc_raw.mjs",
  "jxrc_raw.wasm",
  "worker.mjs",
])

const ISOLATION_HEADERS: Record<string, string> = {
  "Cross-Origin-Opener-Policy": "same-origin",
  "Cross-Origin-Embedder-Policy": "credentialless",
  "Cross-Origin-Resource-Policy": "same-origin",
}

function resolveWasmDir(): string | null {
  const candidates = [
    process.env.JXRC_WASM_DIR,
    path.resolve(ROOT, "../build-wasm32/bindings/wasm"),
    path.resolve(ROOT, "../bindings/yuuka/wasm/dist/wasm32"),
  ].filter((dir): dir is string => Boolean(dir))

  for (const dir of candidates) {
    if (
      existsSync(path.join(dir, "jxrc.wasm")) &&
      existsSync(path.join(dir, "worker.mjs"))
    ) {
      return dir
    }
  }
  return null
}

function getMimeType(file: string): string {
  if (file.endsWith(".html")) return "text/html; charset=utf-8"
  if (file.endsWith(".css")) return "text/css; charset=utf-8"
  if (file.endsWith(".wasm")) return "application/wasm"
  if (file.endsWith(".mjs") || file.endsWith(".js"))
    return "text/javascript; charset=utf-8"
  if (file.endsWith(".svg")) return "image/svg+xml; charset=utf-8"
  if (file.endsWith(".avif")) return "image/avif"
  if (file.endsWith(".webp")) return "image/webp"
  if (file.endsWith(".map")) return "application/json; charset=utf-8"
  return "application/octet-stream"
}

const wasmDir = resolveWasmDir()
if (!wasmDir) {
  console.warn(
    "Warning: wasm32 assets not found. Set JXRC_WASM_DIR or build the wasm32 preset first.",
  )
}

interface BuiltAsset {
  body: Uint8Array
  type: string
}

let assets = new Map<string, BuiltAsset>()

async function buildAppAssets(): Promise<void> {
  const result = await Bun.build({
    entrypoints: [path.join(ROOT, "src/index.html")],
    target: "browser",
    minify: false,
    sourcemap: "inline",
  })

  if (!result.success) {
    const messages = result.logs.map((log) => log.message).join("\n")
    throw new Error(messages || "Failed to bundle demo frontend")
  }

  const next = new Map<string, BuiltAsset>()
  for (const output of result.outputs) {
    const relPath = output.path.replace(/^[./\\]+/, "").replaceAll("\\", "/")
    const bytes = new Uint8Array(await output.arrayBuffer())
    const type = output.type || getMimeType(relPath)
    next.set(`/${relPath}`, { body: bytes, type })
  }
  assets = next
}

await buildAppAssets()

const server = Bun.serve({
  port: Number(process.env.PORT ?? 3000),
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
              "Cache-Control": "no-store",
              ...ISOLATION_HEADERS,
            },
          })
        }
      }
      return new Response("Not Found", {
        status: 404,
        headers: ISOLATION_HEADERS,
      })
    }

    if (url.pathname === "/" || url.pathname === "/index.html") {
      try {
        await buildAppAssets()
      } catch (err) {
        const msg = err instanceof Error ? err.message : String(err)
        return new Response(`<pre>${msg}</pre>`, {
          status: 500,
          headers: {
            "Content-Type": "text/html; charset=utf-8",
            "Cache-Control": "no-store",
            ...ISOLATION_HEADERS,
          },
        })
      }

      const html = assets.get("/index.html")
      if (html) {
        return new Response(new Uint8Array(html.body), {
          headers: {
            "Content-Type": "text/html; charset=utf-8",
            "Cache-Control": "no-store",
            ...ISOLATION_HEADERS,
          },
        })
      }
    }

    const asset = assets.get(url.pathname)
    if (asset) {
      return new Response(new Uint8Array(asset.body), {
        headers: {
          "Content-Type": asset.type || getMimeType(url.pathname),
          "Cache-Control": "no-store",
          ...ISOLATION_HEADERS,
        },
      })
    }

    return new Response("Not Found", {
      status: 404,
      headers: ISOLATION_HEADERS,
    })
  },
})

console.log(`JXRConverter demo running at ${server.url}`)
if (wasmDir) {
  console.log(`Serving wasm32 assets from ${wasmDir}`)
}
