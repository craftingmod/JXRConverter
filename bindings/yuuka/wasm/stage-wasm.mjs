import { cpSync, existsSync } from "node:fs"
import { fileURLToPath } from "node:url"

for (const variant of ["wasm32", "wasm64"]) {
  const source = new URL(`../../../dist/${variant}/`, import.meta.url)
  const target = new URL(`./dist/${variant}/`, import.meta.url)
  if (!existsSync(source)) continue
  for (const file of [
    "index.mjs",
    "index.d.ts",
    "worker.mjs",
    "jxrc.mjs",
    "jxrc.wasm",
    "jxrc_raw.mjs",
    "jxrc_raw.wasm",
    "share/JXRConverter/licenses",
  ]) {
    const src = fileURLToPath(new URL(file, source))
    if (existsSync(src)) {
      cpSync(src, fileURLToPath(new URL(file, target)), {
        recursive: true,
      })
    }
  }
}
