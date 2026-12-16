# WebAssembly

The `wasm64` and `wasm32` presets build a standalone ES module for the JXRConverter byte API.
It uses the same static codecs and C++ processing pipeline as the native engine.
It does not load the Yuuka Node-API addon or build the desktop GUI or CLI.
The [Yuuka package](../bindings/yuuka/README.md#backend-selection) uses `@yuuka-image/wasm` as its automatic fallback on Node.js. For high-level browser usage (including a `sharp`-style chaining API for React, plus Vite and `Bun.serve` hosting helpers), see the [`@yuuka-image/wasm` README](../bindings/yuuka/wasm/README.md).

## Build and test

Use a Linux or WSL checkout with Git, CMake, Ninja and Emscripten 7.0.5.
Run these commands from the checkout after activating the SDK.

```sh
source /path/to/emsdk/emsdk_env.sh
cmake --preset wasm64
cmake --build --preset wasm64 --parallel 8
ctest --test-dir build-wasm64 --output-on-failure
cmake --install build-wasm64 --prefix dist/wasm64 --component Runtime
```

For a 32-bit WebAssembly build (up to 4 GiB memory, no Memory64 requirement), replace `wasm64` with `wasm32` (`build-wasm32`, `dist/wasm32`).

The first configure downloads the pinned sources. Use a separate build directory
from any native build. CTest runs the SDK's Node.js with the HDR JPEG XR sample
from the pinned jpegxr dependency. The Runtime install includes dependency notices.
On hosts with enough memory, run `JXRC_TEST_MEMORY64=1 ctest --test-dir build-wasm64 -V`
to also decode a preview with both input and output above the 4 GiB boundary (`wasm64` only).

## Convert in Node.js

Keep `index.mjs`, `jxrc.mjs` and `jxrc.wasm` together. Save this example as a
module in the project root and run it with a Memory64-capable Node.js runtime.

```js
import { readFile, writeFile } from "node:fs/promises"
import { createConverter } from "./dist/wasm64/index.mjs"

const converter = await createConverter()
try {
  const input = await readFile("capture.jxr")
  console.log(converter.inspect(input))
  const { data, info } = converter.convert(input, {
    mode: "process", target: "avif-pq", threads: 4,
  })
  console.log(info)
  await writeFile("capture.avif", data)
} finally {
  converter.close()
}
```

All inputs are non-empty `Uint8Array` values. Node.js buffers work as well.

| Method | Result |
| --- | --- |
| `inspect(input)` | Image metadata |
| `preview(input, maxEdge = 384)` | `{ data, info }` with RGBA8 pixels and dimensions |
| `convert(input, options)` | `{ data, info }` with an encoded image and conversion metadata |
| `convertAnimation(input, options)` | `{ data, info }` with an encoded animation |
| `createSession(input)` | Reusable session with `convert(options)`, `convertAnimation(options)` and `close()` |
| `close()` | Stops the worker pool and invalidates the converter |

Options follow the C API JSON keys in `src/c_api.cpp`. For example, use
`{ mode: "process", target: "jpeg", sdrToneMap: true }` for SDR JPEG.
Returned bytes are copies and remain valid after the next call or after closing.
Reuse the instance for sequential conversions. Each instance starts 12 workers
to accommodate the persistent pixel pool and codec threads. The `threads` option
controls the per-conversion budget, not the number of preloaded workers.

### CLI example

To use the Wasm build as a portable CLI with Node.js (without native binaries), save a wrapper script such as `jxrconvert-wasm.mjs`:

```js
import { readFile, writeFile } from "node:fs/promises"
import { parseArgs } from "node:util"
import { createConverter } from "./dist/wasm32/index.mjs"

const { values, positionals } = parseArgs({
  allowPositionals: true,
  options: {
    target: { type: "string", default: "avif-pq" },
    mode: { type: "string", default: "process" },
    preset: { type: "string", default: "high" },
    threads: { type: "string", default: "0" },
    "max-edge": { type: "string" },
    "sdr-tone-map": { type: "boolean", default: false },
  },
})

const [inputPath, outputPath] = positionals
if (!inputPath || !outputPath) {
  console.error("Usage: node jxrconvert-wasm.mjs INPUT OUTPUT [--target avif-pq] [--mode process] [--preset high] [--threads 0] [--max-edge N] [--sdr-tone-map]")
  process.exit(2)
}

const converter = await createConverter()
try {
  const input = await readFile(inputPath)
  const options = {
    target: values.target,
    mode: values.mode,
    preset: values.preset,
    threads: Number(values.threads),
    sdrToneMap: values["sdr-tone-map"],
    ...(values["max-edge"] ? { maxEdge: Number(values["max-edge"]) } : {}),
  }
  const { data, info } = converter.convert(input, options)
  await writeFile(outputPath, data)
  console.log(`${info.width}x${info.height} ${info.encoding} -> ${outputPath}`)
} finally {
  converter.close()
}
```

Run it with Node.js (`wasm32` works on standard Node.js; use `./dist/wasm64/index.mjs` if you need >4 GiB memory):

```sh
node jxrconvert-wasm.mjs capture.jxr capture.avif --target avif-pq --mode process
```

## Deployment

The `wasm64` build requires native Memory64, SIMD128, Wasm exception handling and
shared memory; `wasm32` requires SIMD128, Wasm exception handling and shared memory
without Memory64. There is no single-thread fallback. The heap starts
at 64 MiB and can grow to 8 GiB on `wasm64` (4 GiB on `wasm32`), subject to the host's limits. Allow additional
space for JS input, output and intermediate pixel buffers.

Calls are synchronous after initialization. In browsers, import the module from
a dedicated module worker to keep conversion and blocking waits off the UI
thread. Serve the files from the same origin over HTTPS or localhost with
`application/wasm` for the binary. Enable cross-origin isolation on the page
and worker responses.

```http
Cross-Origin-Opener-Policy: same-origin
Cross-Origin-Embedder-Policy: require-corp
```
