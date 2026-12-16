# yuuka

`sharp`-style fluent HDR image converter for **Node.js** and **Bun**, powered by `JXRConverter` (`libjxrc` C ABI + thin Node-API wrapper).

## Install a CI build

Download the `yuuka-image` artifact for your platform from the **yuuka bindings**
workflow and extract the GitHub artifact ZIP. Install the enclosed tarball directly.
For example, on Windows x64 with version 0.6.5, run

```sh
npm install ./yuuka-image-0.6.5-win32-x64.tgz
```

The tarball includes the Node-API addon and engine for one platform only.
Use the matching build for Windows x64, macOS arm64 or Linux x64 (glibc).

## Quick Start

```js
import yuuka from "yuuka-image"

// 1. Buffer-to-Buffer conversion
const { data, info } = await yuuka(inputBuffer)
  .resize(2048)
  .toneMap({ mapper: "skiv-custom", shoulder: 0.5 })
  .avif({ preset: "high", hdr: "gainmap", speed: 6 })
  .toBuffer({ resolveWithObject: true })

// 2. Reuse one decoded ConversionSession across multiple outputs via clone()
const base = yuuka("input.jxr").process()
const [avifGainmap, sdrJpeg, thumb] = await Promise.all([
  base.clone().avif({ hdr: "gainmap", preset: "high" }).toBuffer(),
  base.clone().toneMap().jpeg({ quality: 90 }).toBuffer(),
  base.clone().preview({ maxEdge: 384 }),
])
base.close()

// 3. Direct File-to-File fast path
await yuuka("camera.dng")
  .raw({ hdrMode: "boost", targetNits: 1500 })
  .avif({ hdr: "gainmap" })
  .toFile("output.avif")

// 4. Animated conversion
const animWebp = await yuuka(gifBuffer).animated().webp({ preset: "high" }).toBuffer()

// 5. Global concurrency control
yuuka.concurrency(2)
```

## Low-level Core API (`yuuka-image/core`)

For direct 1:1 `libjxrc` C ABI access (`inspect`, `preview`, `convert`, `ConversionSession`), import from `yuuka-image/core`.

```js
import { inspect, convert, ConversionSession } from "yuuka-image/core"

const info = await inspect(inputBuffer)
const result = await convert(inputBuffer, {
  mode: "process",
  target: "avif-gainmap",
  preset: "high",
})
```

## Running Tests

```sh
bun run --cwd bindings/yuuka test
bun run --cwd bindings/yuuka test:bun
```

## LICENSE
Yuuka's original binding and JavaScript/TypeScript code are licensed under the MIT License, following JXRConverter's original licensing model.

Distributions containing the combined native engine are licensed under GPLv3 due to GPL-licensed components.

JXRConverter and its third-party dependencies retain their respective copyrights and licenses.

See [LICENSE](../../LICENSE), [COPYING](../../COPYING), and [NOTICE](../../NOTICE) for details.
