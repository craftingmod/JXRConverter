import { existsSync, readFileSync } from "node:fs"
import path from "node:path"
import {
  getIsolationHeaders,
  getWasmMimeType,
  matchWasmAsset,
  normalizeBasePath,
  resolveWasmDir,
  type CoepPolicy,
  type JxrcServerOptions,
} from "./web-assets.js"

export type { CoepPolicy, JxrcServerOptions }
export { getIsolationHeaders }

export interface JxrcBunOptions extends JxrcServerOptions {
  /** `Cache-Control` header for served Wasm assets. Defaults to `"public, max-age=3600"`. */
  cacheControl?: string
}

export interface JxrcBunHandler {
  readonly basePath: string
  readonly coep: CoepPolicy
  readonly headers: Record<string, string>
  /** Serves `index.mjs`, `jxrc.mjs`, `jxrc.wasm`, and `worker.mjs` under `basePath`, or returns `null`. */
  serveAsset(req: Request): Promise<Response | null>
  /** Clones `response` with `COOP` and `COEP` headers applied. */
  withIsolation(response: Response): Response
  /** Wraps a `Bun.serve` `fetch` handler to serve Wasm assets and apply isolation headers automatically. */
  wrapFetch(
    handler: (req: Request) => Response | Promise<Response>,
  ): (req: Request) => Promise<Response>
}

/**
 * Creates a `Bun.serve` helper that serves `jxrc.wasm` assets and applies
 * `Cross-Origin-Opener-Policy` / `Cross-Origin-Embedder-Policy` headers (`credentialless` by default).
 */
export function createJxrcHandler(options: JxrcBunOptions = {}): JxrcBunHandler {
  const basePath = normalizeBasePath(options.basePath)
  const coep: CoepPolicy = options.coep ?? "credentialless"
  const headers = getIsolationHeaders(coep)
  const wasmDir = resolveWasmDir(options.wasmDir)
  const cacheControl = options.cacheControl ?? "public, max-age=3600"

  function withIsolation(response: Response): Response {
    const nextHeaders = new Headers(response.headers)
    for (const [key, value] of Object.entries(headers)) {
      nextHeaders.set(key, value)
    }
    return new Response(response.body, {
      status: response.status,
      statusText: response.statusText,
      headers: nextHeaders,
    })
  }

  async function serveAsset(req: Request): Promise<Response | null> {
    if (req.method !== "GET" && req.method !== "HEAD") return null
    const pathname = new URL(req.url).pathname
    const file = matchWasmAsset(pathname, basePath)
    if (!file) return null

    const filePath = path.join(wasmDir, file)
    if (!existsSync(filePath)) return null

    const body = req.method === "HEAD" ? null : readFileSync(filePath)
    return new Response(body, {
      status: 200,
      headers: {
        "Content-Type": getWasmMimeType(file),
        "Cross-Origin-Resource-Policy": "same-origin",
        "Cache-Control": cacheControl,
        ...headers,
      },
    })
  }

  function wrapFetch(handler: (req: Request) => Response | Promise<Response>) {
    return async (req: Request): Promise<Response> => {
      const asset = await serveAsset(req)
      if (asset) return asset
      return withIsolation(await handler(req))
    }
  }

  return {
    basePath,
    coep,
    headers,
    serveAsset,
    withIsolation,
    wrapFetch,
  }
}
