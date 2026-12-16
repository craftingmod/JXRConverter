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

Yuuka (`yuuka-image`) wraps the native `libjxrc` C ABI with a thin Node-API addon and an asynchronous TypeScript/JavaScript API for server-side image conversion.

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

> **Note:** `yuuka-image` is not yet published to npm, so installation is still manual. Download the platform-specific `.tgz` / `.tar.gz` package from [Releases](https://github.com/craftingmod/JXRConverter/releases) (or extract the `yuuka-image` artifact from CI) and install it directly:
>
> ```bash
> npm install ./yuuka-image-<version>-<platform>.tgz
> ```

Each package bundles the Node-API addon and native engine for a single platform: **Windows x64**, **macOS arm64**, or **Linux x64 (glibc)**.

## Usage

```typescript
import yuuka from "yuuka-image"

const output = await yuuka(inputBuffer)
  .process()
  .resize(2048)
  .avif({ preset: "medium", hdr: "gainmap" })
  .toBuffer()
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

## Documentation & Links

- [Runnable examples](https://github.com/craftingmod/yuuka-image-examples)
- [JXRConverter README](../../README.md)
- [Conversion matrix](../../docs/conversion-matrix.md)
- [Dependencies](../../docs/dependencies.md)
- [Download prebuilt packages](https://github.com/craftingmod/JXRConverter/releases)

## Development

Build the TypeScript bundle and run the Node.js or Bun test suite from the repository root:

```bash
bun run --cwd bindings/yuuka build
bun run --cwd bindings/yuuka test
bun run --cwd bindings/yuuka test:bun
```

## License

Yuuka's original binding and JavaScript/TypeScript code are licensed under the [MIT License](../../LICENSE), following JXRConverter's original licensing model. Distributions containing the combined native engine are subject to [GPLv3](../../COPYING) due to GPL-licensed components.

See [NOTICE](../../NOTICE) for third-party copyright and license information.

---

<sub>
**Disclaimer:** The character artwork/logo ('hayase_yuuka.avif') is from *Blue Archive* and is copyrighted to NEXON Games Co., Ltd., NEXON Korea Corp., and Yostar, Inc. It is used purely out of personal appreciation for non-commercial purposes and is excluded from this project's MIT/GPLv3 licenses. This project is not affiliated with or endorsed by the copyright holders.
</sub>
