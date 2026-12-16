import { existsSync } from "node:fs"
import path from "node:path"
import { fileURLToPath } from "node:url"

export type CoepPolicy = "credentialless" | "require-corp"

export interface JxrcIsolationOptions {
  /**
   * Cross-Origin-Embedder-Policy header value.
   * Defaults to `"credentialless"` to avoid blocking external CORS-less assets.
   */
  coep?: CoepPolicy
}

export interface JxrcServerOptions extends JxrcIsolationOptions {
  /** URL path prefix where Wasm assets are served. Defaults to `"/jxrc"`. */
  basePath?: string
  /** Override directory containing `index.mjs`, `jxrc.mjs`, `jxrc.wasm`, and `worker.mjs`. */
  wasmDir?: string
}

export const JXRC_WASM_FILES = [
  "index.mjs",
  "index.d.ts",
  "worker.mjs",
  "jxrc.mjs",
  "jxrc.wasm",
] as const

const JXRC_WASM_FILE_SET = new Set<string>(JXRC_WASM_FILES)

export function normalizeBasePath(basePath = "/jxrc"): string {
  const trimmed = basePath.trim()
  if (!trimmed || trimmed === "/") return ""
  const withLeading = trimmed.startsWith("/") ? trimmed : `/${trimmed}`
  return withLeading.replace(/\/+$/, "")
}

export function getIsolationHeaders(coep: CoepPolicy = "credentialless"): Record<string, string> {
  return {
    "Cross-Origin-Opener-Policy": "same-origin",
    "Cross-Origin-Embedder-Policy": coep,
  }
}

export function resolveWasmDir(wasmDir?: string): string {
  if (wasmDir) return path.resolve(wasmDir)

  const candidates = [
    fileURLToPath(new URL("./wasm32", import.meta.url)),
    fileURLToPath(new URL("../dist/wasm32", import.meta.url)),
    fileURLToPath(new URL("../../../../dist/wasm32", import.meta.url)),
    fileURLToPath(new URL("./wasm64", import.meta.url)),
    fileURLToPath(new URL("../dist/wasm64", import.meta.url)),
    fileURLToPath(new URL("../../../../dist/wasm64", import.meta.url)),
  ]
  for (const candidate of candidates) {
    if (
      existsSync(path.join(candidate, "jxrc.wasm")) ||
      existsSync(path.join(candidate, "index.mjs"))
    ) {
      return candidate
    }
  }
  return candidates[0]!
}

export function matchWasmAsset(pathname: string, basePath: string): string | null {
  const prefix = `${basePath}/`
  if (!pathname.startsWith(prefix)) return null
  const file = pathname.slice(prefix.length)
  if (!file || file.includes("/") || file.includes("\\") || !JXRC_WASM_FILE_SET.has(file)) {
    return null
  }
  return file
}

export function getWasmMimeType(filename: string): string {
  if (filename.endsWith(".wasm")) return "application/wasm"
  if (filename.endsWith(".mjs") || filename.endsWith(".js"))
    return "application/javascript; charset=utf-8"
  if (filename.endsWith(".ts")) return "text/plain; charset=utf-8"
  return "application/octet-stream"
}
