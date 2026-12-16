# WebAssembly

The `wasm64` preset builds a standalone ES module for the JXRConverter byte API.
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

The first configure downloads the pinned sources. Use a separate build directory
from any native build. CTest runs the SDK's Node.js with the HDR JPEG XR sample
from the pinned jpegxr dependency. The Runtime install includes dependency notices.
On hosts with enough memory, run `JXRC_TEST_MEMORY64=1 ctest --test-dir build-wasm64 -V`
to also decode a preview with both input and output above the 4 GiB boundary.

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

## Deployment

The build requires native Memory64, SIMD128, Wasm exception handling and
shared memory. There is no wasm32 or single-thread fallback. The heap starts
at 64 MiB and can grow to 8 GiB subject to the host's limits. Allow additional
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
