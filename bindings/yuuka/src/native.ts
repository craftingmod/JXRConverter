import { createRequire } from "node:module"
import { existsSync } from "node:fs"
import { dirname, join, resolve } from "node:path"
import { fileURLToPath } from "node:url"
import { JxrcError, normalizeError } from "./errors.js"
import { loadWasm } from "./wasm.js"

export interface NativeBufferResult {
  metaJson: string
  data: Buffer
}

export interface Backend {
  version(): string
  abiVersion(): number
  createCancelToken(): unknown
  cancelToken(token: unknown): void
  inspectBytes(input: Uint8Array): Promise<string>
  previewBytes(input: Uint8Array, maxEdge: number, token: unknown): Promise<NativeBufferResult>
  convertBytes(
    input: Uint8Array,
    optionsJson: string | null,
    token: unknown,
  ): Promise<NativeBufferResult>
  convertFile?(inputPath: string, outputPath: string, optionsJson: string | null): Promise<string>
  sessionCreateBytes(input: Uint8Array): Promise<unknown>
  sessionConvertBytes(
    handle: unknown,
    optionsJson: string | null,
    token: unknown,
  ): Promise<NativeBufferResult>
  sessionConvertAnimationBytes(
    handle: unknown,
    optionsJson: string | null,
    token: unknown,
  ): Promise<NativeBufferResult>
  sessionDestroy(handle: unknown): void
}

const require = createRequire(import.meta.url)
const __dirname = dirname(fileURLToPath(import.meta.url))
const pkgRoot = resolve(__dirname, "..")
// Only look outside the package in the source checkout.
const repoRoot = resolve(pkgRoot, "..", "..")
const localBuild = pkgRoot === join(repoRoot, "bindings", "yuuka") ? join(repoRoot, "build") : null

function sharedLibName(): string {
  if (process.platform === "win32") return "jxrc.dll"
  if (process.platform === "darwin") return "libjxrc.0.dylib"
  return "libjxrc.so.0"
}

function platformPackageName(): string | null {
  if (process.platform === "win32" && process.arch === "x64") return "@yuuka-image/win32-x64"
  if (process.platform === "darwin" && process.arch === "arm64") return "@yuuka-image/darwin-arm64"
  if (process.platform === "linux" && process.arch === "x64") return "@yuuka-image/linux-x64-gnu"
  return null
}

function resolvePlatformPackageDir(): string | null {
  const pkgName = platformPackageName()
  if (!pkgName) return null
  try {
    return dirname(require.resolve(`${pkgName}/package.json`))
  } catch {
    return null
  }
}

function resolveWasmPackageEntry(): string | null {
  try {
    if (typeof import.meta.resolve === "function") {
      return fileURLToPath(import.meta.resolve("@yuuka-image/wasm"))
    }
    return require.resolve("@yuuka-image/wasm")
  } catch {
    return null
  }
}

function findFirstExisting(candidates: Array<string | null | undefined>, label: string): string {
  for (const c of candidates) {
    if (c && existsSync(c)) return c
  }
  throw new JxrcError(
    "JXRC_NOT_LOADED",
    `Cannot locate ${label}. Searched:\n${candidates.filter(Boolean).join("\n")}`,
  )
}

function loadNative() {
  const platformDir = resolvePlatformPackageDir()
  function locate(name: string, override?: string) {
    return findFirstExisting(
      [
        override && resolve(override),
        platformDir && join(platformDir, name),
        join(pkgRoot, name),
        localBuild && join(localBuild, name),
        localBuild && name === "libjxrc.0.dylib" ? join(localBuild, "libjxrc.dylib") : null,
        localBuild && name === "libjxrc.so.0" ? join(localBuild, "libjxrc.so") : null,
      ],
      name,
    )
  }
  const addonPath = locate("jxrc_napi.node", process.env.JXRC_ADDON_PATH)
  const libPath = locate(sharedLibName(), process.env.JXRC_LIB_PATH)
  const addon = require(addonPath) as Backend & { loadLibrary(path: string): void }
  addon.loadLibrary(libPath)
  if (addon.abiVersion() !== 1) throw new JxrcError("JXRC_ABI_MISMATCH", "Expected C ABI 1")
  return { kind: "native" as const, addon, libPath, addonPath }
}

async function selectBackend() {
  const mode = process.env.YUUKA_BACKEND ?? "auto"
  if (!["auto", "native", "wasm"].includes(mode)) {
    throw new JxrcError("JXRC_ERR_INVALID_ARG", "YUUKA_BACKEND must be auto, native or wasm")
  }
  let nativeError
  if (mode !== "wasm") {
    try {
      return loadNative()
    } catch (err) {
      if (mode === "native") throw normalizeError(err)
      nativeError = err
    }
  }
  if (process.versions.bun) {
    const reason = nativeError ? String(nativeError) : "YUUKA_BACKEND=wasm is unsupported"
    throw new JxrcError(
      "JXRC_NOT_LOADED",
      `Bun requires the native Yuuka package. ${reason}`,
      nativeError,
    )
  }
  try {
    const entry = findFirstExisting(
      [
        resolveWasmPackageEntry(),
        join(__dirname, "wasm32", "index.mjs"),
        localBuild && join(repoRoot, "dist", "wasm32", "index.mjs"),
        localBuild && join(repoRoot, "build-wasm32", "bindings", "wasm", "index.mjs"),
        join(__dirname, "wasm64", "index.mjs"),
        localBuild && join(repoRoot, "dist", "wasm64", "index.mjs"),
        localBuild && join(repoRoot, "build-wasm64", "bindings", "wasm", "index.mjs"),
      ],
      "Wasm runtime",
    )
    const addon = await loadWasm(entry)
    return {
      kind: "wasm" as const,
      addon,
      libPath: join(dirname(entry), "jxrc.wasm"),
      addonPath: entry,
    }
  } catch (err) {
    const reason = nativeError ? `Native loading failed: ${String(nativeError)}\n` : ""
    throw new JxrcError("JXRC_NOT_LOADED", `${reason}Wasm loading failed: ${String(err)}`, err)
  }
}

const { kind, addon, libPath, addonPath } = await selectBackend()
export const backend: Backend = addon
export function getBackend(): "native" | "wasm" {
  return kind
}

export function getLibraryPath(): string {
  return libPath
}

export function getAddonPath(): string {
  return addonPath
}

export function withAbortSignal<T>(
  signal: AbortSignal | undefined,
  fn: (token: unknown) => Promise<T>,
): Promise<T> {
  if (!signal) {
    return Promise.resolve()
      .then(() => fn(null))
      .catch((e: unknown) => {
        throw normalizeError(e)
      })
  }
  if (signal.aborted) {
    return Promise.reject(new JxrcError("JXRC_ERR_CANCELLED", "Operation cancelled"))
  }
  const token = backend.createCancelToken()
  const onAbort = () => backend.cancelToken(token)
  signal.addEventListener("abort", onAbort, { once: true })
  return Promise.resolve()
    .then(() => fn(token))
    .catch((e: unknown) => {
      throw normalizeError(e)
    })
    .finally(() => {
      signal.removeEventListener("abort", onAbort)
    })
}
