import { copyFileSync, existsSync, mkdirSync, readFileSync } from "node:fs"
import type { IncomingMessage, ServerResponse } from "node:http"
import path from "node:path"
import {
  JXRC_WASM_FILES,
  getIsolationHeaders,
  getWasmMimeType,
  matchWasmAsset,
  normalizeBasePath,
  resolveWasmDir,
  type CoepPolicy,
  type JxrcServerOptions,
} from "./web-assets.js"

export type { CoepPolicy, JxrcServerOptions }

export interface JxrcVitePluginOptions extends JxrcServerOptions {
  /**
   * Apply `Cross-Origin-Opener-Policy` and `Cross-Origin-Embedder-Policy` headers
   * on Vite dev and preview server responses. Defaults to `true`.
   */
  isolate?: boolean
}

interface ViteServerLike {
  middlewares: {
    use(fn: (req: IncomingMessage, res: ServerResponse, next: () => void) => void): void
  }
}

interface ViteResolvedConfigLike {
  root: string
  build: { outDir: string }
}

/**
 * Vite plugin that serves `jxrc.wasm` assets during dev/preview, applies COOP/COEP
 * headers (`credentialless` by default), and copies the assets into `outDir` on build.
 */
export function jxrcPlugin(options: JxrcVitePluginOptions = {}) {
  const basePath = normalizeBasePath(options.basePath)
  const coep: CoepPolicy = options.coep ?? "credentialless"
  const isolate = options.isolate ?? true
  const isolationHeaders = getIsolationHeaders(coep)
  let outDir = "dist"

  function createMiddleware() {
    const wasmDir = resolveWasmDir(options.wasmDir)
    return (req: IncomingMessage, res: ServerResponse, next: () => void) => {
      if (isolate) {
        for (const [key, value] of Object.entries(isolationHeaders)) {
          res.setHeader(key, value)
        }
      }

      const rawUrl = req.url ?? "/"
      const pathname = rawUrl.split("?")[0] ?? "/"
      const file = matchWasmAsset(pathname, basePath)
      if (!file) {
        next()
        return
      }

      const filePath = path.join(wasmDir, file)
      if (!existsSync(filePath)) {
        next()
        return
      }

      const body = readFileSync(filePath)
      res.statusCode = 200
      res.setHeader("Content-Type", getWasmMimeType(file))
      res.setHeader("Cross-Origin-Resource-Policy", "same-origin")
      res.end(body)
    }
  }

  return {
    name: "yuuka-image-jxrc",
    configResolved(config: ViteResolvedConfigLike) {
      outDir = path.resolve(config.root, config.build.outDir)
    },
    configureServer(server: ViteServerLike) {
      server.middlewares.use(createMiddleware())
    },
    configurePreviewServer(server: ViteServerLike) {
      server.middlewares.use(createMiddleware())
    },
    writeBundle() {
      const wasmDir = resolveWasmDir(options.wasmDir)
      const relativeTarget = basePath.replace(/^\//, "")
      const targetDir = relativeTarget ? path.join(outDir, relativeTarget) : outDir
      mkdirSync(targetDir, { recursive: true })
      for (const file of JXRC_WASM_FILES) {
        const src = path.join(wasmDir, file)
        if (existsSync(src)) {
          copyFileSync(src, path.join(targetDir, file))
        }
      }
    },
  }
}
