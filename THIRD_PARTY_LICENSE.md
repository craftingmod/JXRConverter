# Third-Party Notices

This distribution (`yuuka`) bundles native libraries compiled into the prebuilt native packages/wheels (`-DJXRC_ENABLE_GPL=OFF`).

> Note: Optional GPL components (**Exiv2**, **MPCVR**) and desktop UI components (**Qt**, **SKIV**) are **not** included in the prebuilt `-DJXRC_ENABLE_GPL=OFF` packages.

## Bundled Libraries

| Library | URL | License |
| :--- | :--- | :--- |
| libultrahdr | https://github.com/google/libultrahdr | Apache-2.0 / MIT |
| libjpeg-turbo | https://github.com/libjpeg-turbo/libjpeg-turbo | IJG / BSD-3-Clause / zlib |
| libjxl | https://github.com/libjxl/libjxl | BSD-3-Clause |
| Brotli (libjxl submodule) | https://github.com/google/brotli | MIT |
| Highway (libjxl submodule) | https://github.com/google/highway | Apache-2.0 / BSD-3-Clause |
| skcms (libjxl submodule) | https://skia.org/docs/user/skcms/ | BSD-3-Clause |
| libavif | https://github.com/AOMediaCodec/libavif | BSD-2-Clause |
| libaom | https://aomedia.googlesource.com/aom/ | BSD-2-Clause + Patent License |
| libheif | https://github.com/strukturag/libheif | LGPL-3.0-or-later |
| libde265 | https://github.com/strukturag/libde265 | LGPL-3.0-or-later |
| LibRaw | https://github.com/LibRaw/LibRaw | LGPL-2.1-only (CDDL-1.0 alternative not selected; separate shared library `jxrc_raw` in native builds, separate `jxrc_raw.wasm` module in WebAssembly builds) |
| JPEG XR | https://github.com/bvibber/jpegxr | BSD-2-Clause |
| libpng | https://github.com/pnggroup/libpng | libpng |
| libwebp | https://github.com/webmproject/libwebp | BSD-3-Clause + Patent License |
| libtiff | https://gitlab.com/libtiff/libtiff | libtiff |
| zlib | https://github.com/madler/zlib | Zlib |
| OpenEXR | https://github.com/AcademySoftwareFoundation/openexr | BSD-3-Clause |
| Imath | https://github.com/AcademySoftwareFoundation/Imath | BSD-3-Clause |
| libdeflate (OpenEXR vendored) | https://github.com/ebiggers/libdeflate | MIT |
| OpenJPH (OpenEXR vendored) | https://github.com/aous72/OpenJPH | BSD-2-Clause |
| Zstandard (OpenEXR vendored) | https://github.com/facebook/zstd | BSD-3-Clause |
| stb_image | https://github.com/nothings/stb | Public Domain / MIT |

## Full License Texts

- LGPLv3: see `COPYING` and `COPYING.LESSER`
- LGPLv2.1 (`LibRaw`): see `LICENSE.LGPL21`