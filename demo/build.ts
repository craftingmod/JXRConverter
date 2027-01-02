import { cpSync, existsSync, mkdirSync, rmSync } from "node:fs"
import path from "node:path"

const ROOT = import.meta.dir
const DIST_DIR = path.join(ROOT, "dist")
const WASM_FILES = [
  "index.mjs",
  "jxrc.mjs",
  "jxrc.wasm",
  "jxrc_raw.mjs",
  "jxrc_raw.wasm",
  "worker.mjs",
] as const

function resolveWasmDir(): string | null {
  const candidates = [
    process.env.JXRC_WASM_DIR,
    path.resolve(ROOT, "../build-wasm32/bindings/wasm"),
    path.resolve(ROOT, "../bindings/yuuka/wasm/dist/wasm32"),
  ].filter((dir): dir is string => Boolean(dir))

  for (const dir of candidates) {
    if (WASM_FILES.every((file) => existsSync(path.join(dir, file)))) {
      return dir
    }
  }
  return null
}

rmSync(DIST_DIR, { recursive: true, force: true })
mkdirSync(DIST_DIR, { recursive: true })

const result = await Bun.build({
  entrypoints: [path.join(ROOT, "src/index.html")],
  outdir: DIST_DIR,
  target: "browser",
  minify: true,
  sourcemap: "external",
})

if (!result.success) {
  for (const log of result.logs) {
    console.error(log)
  }
  process.exit(1)
}

const headersSrc = path.join(ROOT, "public/_headers")
if (existsSync(headersSrc)) {
  cpSync(headersSrc, path.join(DIST_DIR, "_headers"))
}

const wasmDir = resolveWasmDir()
if (wasmDir) {
  const wasmOut = path.join(DIST_DIR, "jxrc")
  mkdirSync(wasmOut, { recursive: true })
  for (const file of WASM_FILES) {
    cpSync(path.join(wasmDir, file), path.join(wasmOut, file))
  }
  console.log(`Copied wasm32 assets from ${wasmDir} -> dist/jxrc`)
} else {
  console.warn(
    "Warning: wasm32 assets not found. Set JXRC_WASM_DIR or build the wasm32 preset first.",
  )
}

console.log(`Built ${result.outputs.length} files into dist/`)
