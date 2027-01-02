<h1 align="center">
<img src="./assets/icons/jxrconverter.svg" width="200" alt="JXRConverter">
<img src="./assets/icons/hayase_yuuka.avif" width="200" alt="hayase_yuuka">
<br>JXRConverter &#124; Yuuka<br>
</h1>

<p align="center">
  <a href="https://github.com/craftingmod/JXRConverter/actions/workflows/release.yml">
    <img src="https://github.com/craftingmod/JXRConverter/actions/workflows/release.yml/badge.svg" alt="Release">
  </a>
  <a href="https://github.com/craftingmod/JXRConverter/releases">
    <img src="https://img.shields.io/github/v/release/craftingmod/JXRConverter" alt="Latest Release">
  </a>
  <a href="https://yuuka.aly.ac/">
    <img src="https://img.shields.io/badge/Web%20Demo-yuuka.aly.ac-blue?style=flat" alt="Web Demo">
  </a>
  <br>
  <a href="./THIRD_PARTY_LICENSE.md">
    <img alt="Source & CLI License" src="https://img.shields.io/badge/MIT%20%26%20GPLv3%20%26%20LGPLv2.1-blue?style=flat&label=CLI">
  </a>
  <a href="./THIRD_PARTY_LICENSE.md">
    <img alt="Library License" src="https://img.shields.io/badge/MIT%20%26%20LGPLv3%20%26%20LGPLv2.1-red?style=flat&label=library">
  </a>
</p>

> *Blue Archive* and the character Hayase Yuuka are © NEXON Games Co., Ltd. / NEXON Korea Corp. / Yostar, Inc. This logo is used for non-commercial fan purposes only (not covered by the project's MIT/GPLv3 license) and has no official affiliation.

**A customized JXRConverter fork with extended HDR image processing and Yuuka Node.js bindings.**

This project is based on [JXRConverter](https://github.com/zmz125000/JXRConverter), an HDR image conversion library originally extracted from [LocalViewer](https://github.com/zmz125000/LocalViewer).

This fork focuses on extending its image conversion capabilities and making them accessible to server-side JavaScript applications.

For the original project and desktop application, please visit the [upstream repository](https://github.com/zmz125000/JXRConverter).

## Capabilities & Supported Formats

- **Inputs**: JPEG, PNG, WebP, GIF, JPEG XR (JXR), JPEG XL (JXL), AVIF, HEIF, OpenEXR, Radiance HDR, PFM, TIFF, and camera RAW.
- **Outputs**: JPEG, PNG/APNG, WebP, AVIF, and JPEG XL — supporting SDR, ISO 21496-1 / Ultra HDR Gain Map, PQ, HLG, scRGB, Linear HDR, and animated sequences.
- **Processing**: Float32 linear-light pipeline, HDR-to-SDR tone mapping (SKIV & MPCVR), RAW HDR rendering, and automatic wide-color-gamut color management.

See the [conversion matrix](docs/conversion-matrix.md) for the full input/output support matrix.

The [WebAssembly build](docs/wasm.md) exposes the conversion engine to Node.js and browser workers with Memory64, SIMD128 and pthreads.

## What's different in this fork?

- Extended color space preservation and conversion controls.
- Configurable Gain Map encoding and compression.
- Animated image conversion, including HDR AVIF and JPEG XL.
- Additional AVIF and JPEG XL encoder controls.
- C ABI and Node-API bindings.
- Reusable decoding sessions for generating multiple outputs.
- Prebuilt CLI and Node.js binding packages.

### Scope of This Fork

This fork primarily focuses on the conversion engine, CLI, and Yuuka's Node.js bindings.

The desktop GUI is not maintained or distributed by this fork. If you are looking for a standalone desktop image converter, please visit the original [JXRConverter](https://github.com/zmz125000/JXRConverter) project.

JXRConverter is an amazing project. I simply wanted to bring its capabilities into my JavaScript applications.

## Yuuka

**Node.js bindings for JXRConverter, with a sharp-inspired API.**

Yuuka (`yuuka-image`) provides a fluent, asynchronous image conversion API for Node.js and Bun. Node.js automatically loads the bundled WebAssembly engine if the native addon or library cannot load. Bun requires the native engine.

```typescript
import yuuka from "yuuka-image"

const output = await yuuka(inputBuffer)
  .process()
  .resize(2048)
  .avif({ preset: "medium", hdr: "gainmap" })
  .toBuffer()
```

Use `yuuka.getBackend()` to see whether the active engine is `native` or `wasm`. The Wasm fallback needs a Memory64-capable Node.js runtime.

```bash
npm install yuuka-image
```

Prebuilt native binaries are automatically installed for **Windows x64**, **macOS arm64**, and **Linux x64 (glibc)**.

- [npm package](https://www.npmjs.com/package/yuuka-image)
- [Yuuka documentation](bindings/yuuka/README.md)
- [Runnable examples](https://github.com/craftingmod/yuuka-image-examples)
- [Download prebuilt packages](https://github.com/craftingmod/JXRConverter/releases)

## CLI

The standalone `jxrconvert` CLI remains available.

```bash
jxrconvert input.jpg output.avif \
  --mode process \
  --target avif-gainmap \
  --preset medium \
  --max-edge 2048
```

Run `jxrconvert --help` or [view CLI.md](./docs/cli.md) for available options.

## Documentation

- [CLI usage](docs/cli.md)
- [Conversion matrix](docs/conversion-matrix.md)
- [Port status](docs/port-status.md)
- [Dependencies](docs/dependencies.md)
- [Yuuka API](bindings/yuuka/README.md)
- [Yuuka examples](https://github.com/craftingmod/yuuka-image-examples)

## Build

This project uses CMake and builds its pinned native dependencies from source.
Requires CMake 3.22+, a C/C++17 compiler, Git, and NASM on x86 (Ninja is recommended). Dependencies are pinned and built from source (see [Dependencies](docs/dependencies.md)), and the initial build requires network access.

```bash
# Default build (includes GPL-licensed components: Exiv2 and MPCVR)
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build --target jxrconvert -j 6

# Non-GPL / LGPL-compatible build (excludes Exiv2 and MPCVR; uses built-in EXIF preservation)
cmake -S . -B build-nongpl -G Ninja -DCMAKE_BUILD_TYPE=Release -DJXRC_ENABLE_GPL=OFF
cmake --build build-nongpl --target jxrconvert -j 6
```

Set `-DJXRC_ENABLE_GPL=OFF` to build without GPL-licensed components (Exiv2 and the MPCVR tone mapper). In non-GPL builds, photographic EXIF preservation is handled by a built-in MIT-compatible implementation (`src/native/exif_metadata_nongpl.cpp`), and the MPCVR tone mapper is disabled. CI and release builds for this fork use `-DJXRC_ENABLE_GPL=OFF`. Note that LGPL dependencies (`libheif` and `libde265` under LGPLv3+, and `LibRaw` under LGPLv2.1-only) still apply; in all native builds, `LibRaw` is built as a separate shared library (`jxrc_raw`), and in WebAssembly builds it is separated into `jxrc_raw.wasm`.

Prebuilt packages are available on the [Releases](https://github.com/craftingmod/JXRConverter/releases) page.

## Project Status

This is an independently maintained, experimental fork of JXRConverter.

Development primarily focuses on the CLI, native conversion engine, and Yuuka bindings. The original desktop GUI source is retained but is not a primary maintenance or distribution target of this fork.

Portions of the code, tests, and documentation in this fork were developed with AI assistance and reviewed/tested by the maintainer.

## Credits
- [libultrahdr](https://github.com/google/libultrahdr)
- [libjpeg-turbo](https://github.com/libjpeg-turbo/libjpeg-turbo)
- [libjxl](https://github.com/libjxl/libjxl) and [skcms](https://skia.org/docs/user/skcms/)
- [libavif](https://github.com/AOMediaCodec/libavif), [libaom](https://aomedia.googlesource.com/aom/), and [dav1d](https://code.videolan.org/videolan/dav1d)
- [libheif](https://github.com/strukturag/libheif) and [libde265](https://github.com/strukturag/libde265)
- [LibRaw](https://github.com/LibRaw/LibRaw)
- [JPEG XR](https://github.com/bvibber/jpegxr)
- [libpng](https://github.com/pnggroup/libpng), [libwebp](https://github.com/webmproject/libwebp), [libtiff](https://gitlab.com/libtiff/libtiff), and [zlib](https://github.com/madler/zlib)
- [stb_image](https://github.com/nothings/stb)
- [Exiv2](https://github.com/Exiv2/exiv2)
- [Qt](https://www.qt.io/)
- [SKIV](https://github.com/SpecialKO/SKIV)
- [MPCVR](https://github.com/Aleksoid1978/VideoRenderer/)

### Related Links
- [Pictureflect Photo Viewer](https://pictureflect.com/)
- [HDRFrame](https://apps.microsoft.com/detail/9p4ngn61cr4t)
- [jxr2uhdr](https://github.com/tfx2001/jxr2uhdr/)
- [HDR2gainmapApp](https://github.com/vastunghia/HDR2gainmapApp)
- [Win11 HDR sRGB fix](https://github.com/HiBluey/Fuck-sRGB)

------

This project builds upon the work of [JXRConverter](https://github.com/zmz125000/JXRConverter), [LocalViewer](https://github.com/zmz125000/LocalViewer), and their underlying open-source libraries.

Special thanks to the original developers and contributors.

## License

JXRConverter's original source code is licensed under the [MIT License](LICENSE). Combined distributions depend on the selected build configuration:

- **Default / GPL builds** (including Exiv2 and the MPCVR tone mapper): subject to [GPLv3](COPYING) alongside MIT and the separate LGPLv2.1-only `LibRaw` module (`jxrc_raw`).
- **Non-GPL library and release builds** (`-DJXRC_ENABLE_GPL=OFF`, including prebuilt `yuuka-image` packages): exclude Exiv2 and MPCVR, and bundle `libheif`/`libde265` under [LGPLv3+](COPYING.LESSER) ([GPLv3 base text](COPYING)) and `LibRaw` under [LGPLv2.1-only](LICENSE.LGPL21) (kept separate as `jxrc_raw` in native builds and `jxrc_raw.wasm` in WebAssembly builds).

See [THIRD_PARTY_LICENSE.md](THIRD_PARTY_LICENSE.md) and [NOTICE](NOTICE) for full third-party license details and notices.

------
<sub>
**Disclaimer:** The character artwork/logo ('hayase_yuuka.avif') is from *Blue Archive* and is copyrighted to NEXON Games Co., Ltd., NEXON Korea Corp., and Yostar, Inc. It is used purely out of personal appreciation for non-commercial purposes and is excluded from this project's open-source licenses. This project is not affiliated with or endorsed by the copyright holders.
</sub>
