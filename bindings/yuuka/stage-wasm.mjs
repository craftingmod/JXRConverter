import { cpSync, existsSync } from "node:fs"
import { fileURLToPath } from "node:url"

const source = new URL("../../dist/wasm64/", import.meta.url)
const target = new URL("./dist/wasm64/", import.meta.url)
if (existsSync(source)) {
  for (const file of ["index.mjs", "index.d.ts", "jxrc.mjs", "jxrc.wasm", "share/JXRConverter/licenses"]) {
    cpSync(fileURLToPath(new URL(file, source)), fileURLToPath(new URL(file, target)), {
      recursive: true,
    })
  }
}
