<h1 align="center">
<img src="https://raw.githubusercontent.com/zmz125000/LocalViewer-art/refs/heads/master/JXRConverter.svg" width="200" alt="JXRConverter">
<img src="../../assets/icons/hayase_yuuka.avif" width="200" alt="hayase_yuuka">
<br>JXRConverter &#124; Yuuka<br>
</h1>

<p align="center">
  <a href="https://github.com/craftingmod/JXRConverter/actions/workflows/release.yml">
    <img src="https://github.com/craftingmod/JXRConverter/actions/workflows/release.yml/badge.svg" alt="Release">
  </a>
  <a href="https://github.com/craftingmod/JXRConverter/releases">
    <img src="https://img.shields.io/github/v/release/craftingmod/JXRConverter" alt="Latest Release">
  </a>
  <a href="#license">
    <img src="https://img.shields.io/badge/license-MIT%20%2B%20GPLv3-blue" alt="License: MIT + GPLv3">
  </a>
</p>

> _Blue Archive_ and the character Hayase Yuuka are © NEXON Games Co., Ltd. / NEXON Korea Corp. / Yostar, Inc. This logo is used for non-commercial fan purposes only (not covered by the project's MIT/GPLv3 license) and has no official affiliation.

**A `sharp`-inspired fluent HDR image converter for Node.js and Bun, powered by [JXRConverter](../../README.md).**

Yuuka (`yuuka-image`) exposes the same asynchronous API through a native Node-API addon and a bundled WebAssembly engine.

Built on [this JXRConverter fork](../../README.md), based on the upstream [JXRConverter](https://github.com/zmz125000/JXRConverter) project originally extracted from [LocalViewer](https://github.com/zmz125000/LocalViewer).

## Highlights

- **Fluent Pipeline**: Chainable `yuuka(input)` API supporting `Buffer` and file-path inputs/outputs.
- **HDR & Color Management**: Float32 linear-light processing, ISO 21496-1 / Ultra HDR Gain Map, PQ, HLG, scRGB, Linear HDR, and HDR-to-SDR tone mapping (SKIV & MPCVR).
- **Reusable Sessions**: Decode once and fan out multiple outputs via `clone()` on a shared `ConversionSession`.
- **RAW & Animated Images**: Camera RAW HDR rendering and animated WebP, AVIF, and JPEG XL conversion.
- **Low-level Access**: Direct 1:1 `libjxrc` C ABI bindings via `yuuka-image/core`.

See the [conversion matrix](../../docs/conversion-matrix.md) for supported input/output formats.

## Installation

Requires **Node.js 18+** or **Bun**.

```bash
npm install yuuka-image
```

Prebuilt native binaries are automatically installed via platform packages (`@yuuka-image/*`) for **Windows x64**, **macOS arm64**, and **Linux x64 (glibc)**. Standalone `.tgz` archives remain available on [Releases](https://github.com/craftingmod/JXRConverter/releases).

## Usage

```typescript
import yuuka from "yuuka-image"

const output = await yuuka(inputBuffer)
  .process()
  .resize(2048)
  .avif({ preset: "medium", hdr: "gainmap" })
  .toBuffer()
```

For multi-output pipelines, use `clone()` to share one decoded `ConversionSession`. Use `resizeAfter()` (post-tone-map scaling) to emit multiple sizes and formats while keeping the cached float32 `linear` (and tone-mapped SDR) buffers intact (`resize()` is an alias for `resizeBefore()`):

```typescript
const base = yuuka(inputBuffer).process()
try {
  const hdr = await base.clone().avif({ hdr: "pq", preset: "high" }).toBuffer()

  const sdr = base.clone().toneMap()
  const sdrMain = await sdr.clone().resizeAfter(1600).avif({ preset: "medium" }).toBuffer()
  const thumb = await sdr.clone().resizeAfter(512).webp({ quality: 80 }).toBuffer()
} finally {
  base.close()
}
```

For direct 1:1 `libjxrc` C ABI access (`inspect`, `preview`, `convert`, `ConversionSession`), import from `yuuka-image/core`:

```typescript
import { inspect, convert } from "yuuka-image/core"

const info = await inspect(inputBuffer)
const result = await convert(inputBuffer, {
  mode: "process",
  target: "avif-gainmap",
  preset: "high",
})
```

For full runnable examples (multi-output `clone()`, camera RAW, animated conversion, and concurrency control), see [yuuka-image-examples](https://github.com/craftingmod/yuuka-image-examples).

### CLI (Wasm)

Run the standalone Wasm CLI directly with `npx` (no native platform binaries required):

```bash
npx @yuuka-image/wasm input.jxr output.avif --target avif-gainmap --preset medium
# or with -p:
npx -p @yuuka-image/wasm jxrconvert input.jxr output.avif --target avif-gainmap --preset medium
```

Or install globally to use `jxrconvert` (or `yuuka-image`) directly:

```bash
npm install -g @yuuka-image/wasm
jxrconvert input.jxr output.avif --target avif-gainmap --preset medium
# or:
yuuka-image input.jxr output.avif --target avif-gainmap --preset medium
```

Run `npx @yuuka-image/wasm --help` (or `jxrconvert --help`) for all options (`--mode`, `--quality`, `--max-edge`, `--sdr-tone-map`, `--animated`, etc.).

### Web (Wasm)

Install the standalone `@yuuka-image/wasm` package (no native platform binaries) and use the same `sharp`-style chaining API in a browser dedicated Module Worker via `@yuuka-image/wasm/web`:

```bash
npm install @yuuka-image/wasm
```

```typescript
import { createYuuka } from "@yuuka-image/wasm/web"

const yuuka = createYuuka({ baseUrl: "/jxrc" })

const output = await yuuka(inputBytes)
  .process()
  .resize(2048)
  .avif({ preset: "medium", hdr: "gainmap" })
  .toBuffer()
```

For low-level Worker RPC without the fluent pipeline, `createWebConverter` is also exported from `@yuuka-image/wasm/web`.

Use the built-in helpers to serve the Wasm assets (`index.mjs`, `jxrc.mjs`, `jxrc.wasm`, `worker.mjs`) with the required `Cross-Origin-Opener-Policy` and `Cross-Origin-Embedder-Policy` headers (`coep` defaults to `"credentialless"` and can be set to `"require-corp"`):

**Vite (`vite.config.ts`)**

```typescript
import { defineConfig } from "vite"
import { jxrcPlugin } from "@yuuka-image/wasm/vite"

export default defineConfig({
  plugins: [jxrcPlugin({ basePath: "/jxrc", coep: "credentialless" })],
})
```

**Bun (`Bun.serve`)**

```typescript
import { createJxrcHandler } from "@yuuka-image/wasm/bun"

const jxrc = createJxrcHandler({ basePath: "/jxrc", coep: "credentialless" })

Bun.serve({
  port: 3000,
  fetch: jxrc.wrapFetch(() => new Response(Bun.file("./dist/index.html"))),
})
```

> Browser execution requires Memory64, SIMD128, Wasm exception handling, and `SharedArrayBuffer` (cross-origin isolation). See [docs/wasm.md](../../docs/wasm.md) for details.

## Documentation & Links

- [Runnable examples](https://github.com/craftingmod/yuuka-image-examples)
- [JXRConverter README](../../README.md)
- [Conversion matrix](../../docs/conversion-matrix.md)
- [Dependencies](../../docs/dependencies.md)
- [Download prebuilt packages](https://github.com/craftingmod/JXRConverter/releases)

## Backend selection

On Node.js, Yuuka tries the native addon and shared library at import time. If either is missing, cannot load, or reports an incompatible C ABI, Yuuka loads the `@yuuka-image/wasm` Memory64 package (installed via `optionalDependencies`). This works with `node --no-addons` when `@yuuka-image/wasm` is installed. Conversion errors are returned directly without retrying the operation.

**Bun supports only the native backend.** Install the matching optional platform package. If native loading fails or `YUUKA_BACKEND=wasm` is set, the import fails with `JXRC_NOT_LOADED`.

Both `yuuka.getBackend()` and the named `getBackend()` export from `yuuka-image/core` return `"native"` or `"wasm"`. On Wasm, `getAddonPath()` points to the ES module and `getLibraryPath()` points to the binary.

| `YUUKA_BACKEND` before import | Behavior                                 |
| ----------------------------- | ---------------------------------------- |
| `auto` (default)              | Prefer native, then try Wasm             |
| `native`                      | Require native and report loading errors |
| `wasm`                        | Skip native loading                      |

The fallback requires a Node.js runtime with Memory64, SIMD128, shared memory and Wasm exception handling. It was tested on Node.js 24 and 26. Node.js runs one dedicated worker with an internal pthread pool.

The Wasm worker processes jobs sequentially and uses codec threads within each job. File conversion goes through memory. AbortSignal prevents queued Node.js jobs from starting and discards cancelled results. An already running synchronous codec call may finish before the cancellation is reported.

## Development

To include the fallback, first [build and install the Wasm runtime](../../docs/wasm.md) into `dist/wasm64`. Building `@yuuka-image/wasm` copies the runtime and its licenses into `bindings/yuuka/wasm/dist/wasm64`. Native-only development still works without this step. From the repository root, run

```bash
bun run --cwd bindings/yuuka build
bun run --cwd bindings/yuuka/wasm build
bun run --cwd bindings/yuuka test
bun run --cwd bindings/yuuka test:bun
YUUKA_BACKEND=wasm node bindings/yuuka/test.ts
bash tools/pack_yuuka_meta.sh --verify
```

## License

Yuuka's original binding and JavaScript/TypeScript code are licensed under the [MIT License](../../LICENSE), following JXRConverter's original licensing model. Distributions containing the combined native engine are subject to [GPLv3](../../COPYING) due to GPL-licensed components.

See [NOTICE](../../NOTICE) for third-party copyright and license information.

---

<sub>
**Disclaimer:** The character artwork/logo ('hayase_yuuka.avif') is from *Blue Archive* and is copyrighted to NEXON Games Co., Ltd., NEXON Korea Corp., and Yostar, Inc. It is used purely out of personal appreciation for non-commercial purposes and is excluded from this project's MIT/GPLv3 licenses. This project is not affiliated with or endorsed by the copyright holders.
</sub>
