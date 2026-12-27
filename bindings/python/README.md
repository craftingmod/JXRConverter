<h1 align="center">
<img src="https://raw.githubusercontent.com/zmz125000/LocalViewer-art/refs/heads/master/JXRConverter.svg" width="200" alt="JXRConverter">
<img src="../../assets/icons/hayase_yuuka.avif" width="200" alt="hayase_yuuka">
<br>JXRConverter &#124; Yuuka (Python)<br>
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

**A `sharp`-inspired fluent HDR image converter for Python, powered by [JXRConverter](../../README.md).**

Yuuka (`yuuka`) provides zero-dependency Python 3.11+ bindings wrapping `include/jxrc/jxrc_c.h` via `ctypes`.

Built on [this JXRConverter fork](../../README.md), based on the upstream [JXRConverter](https://github.com/zmz125000/JXRConverter) project originally extracted from [LocalViewer](https://github.com/zmz125000/LocalViewer).

## Highlights

- **Fluent Pipeline**: Immutable, chainable `yuuka.open()` / `yuuka.from_file()` / `yuuka.from_bytes()` API with keyword arguments and type hints.
- **Zero Dependencies**: Pure Python 3.11+ standard library (`ctypes`) — no external runtime dependencies required.
- **HDR & Color Management**: Float32 linear-light processing, ISO 21496-1 / Ultra HDR Gain Map, PQ, HLG, scRGB, Linear HDR, and HDR-to-SDR tone mapping (SKIV & MPCVR).
- **Reusable Sessions**: Decode once and fan out multiple outputs with `with yuuka.open(...) as img:` (backed by a shared `yuuka.jxrc.Session`).
- **RAW & Animated Images**: Camera RAW HDR rendering and animated WebP, AVIF, and JPEG XL conversion.
- **Low-level Access**: Direct 1:1 `libjxrc` C ABI bindings via `yuuka.jxrc`.

See the [conversion matrix](../../docs/conversion-matrix.md) for supported input/output formats.

## Installation

Requires **Python 3.11+**.

```bash
pip install yuuka
# or with uv:
uv pip install yuuka
```

Self-contained platform wheels (`py3-none-<platform>.whl`) bundle the native `jxrc` shared library and third-party license notices. Prebuilt wheels are also available on [Releases](https://github.com/craftingmod/JXRConverter/releases).

## Usage

```python
import yuuka

out = (
    yuuka.from_file("input.jxr")
    .process()
    .resize(2048)
    .avif(preset="medium", hdr="gainmap")
    .to_bytes()
)
```

Save directly to a file:

```python
yuuka.from_file("input.jxr").process().resize(2048).jxl(quality=85).save("output.jxl")
```

Reuse one decoded session across multiple outputs using a context manager. Use `resize_after()` (post-tone-map scaling) to emit multiple sizes and formats while keeping the cached float32 `linear` (and tone-mapped SDR) buffers intact (`resize()` is an alias for `resize_before()`):

```python
with yuuka.open("input.jxr") as img:
    info = img.metadata()
    print(info.width, info.height, info.format)

    base = img.process()
    base.avif(hdr="pq", preset="high").save("output_hdr.avif")

    sdr = base.tone_map()
    sdr.resize_after(1600).avif(preset="medium").save("output_sdr.avif")
    sdr.resize_after(512).webp(quality=80).save("thumb.webp")
```

For direct 1:1 `libjxrc` C ABI access (`inspect_bytes`, `preview_bytes`, `convert_bytes`, `convert_file`, `Session`, `CancelToken`), import from `yuuka.jxrc`:

```python
from yuuka import jxrc

data = open("input.jxr", "rb").read()
info = jxrc.inspect_bytes(data)
print(info.width, info.height, info.format)

out = jxrc.convert_bytes(data, {"target": "avif", "mode": "process", "preset": "high"})
open("output.avif", "wb").write(out.data)
```

## Library Lookup Order

1. Explicit `yuuka.jxrc.load_library(path)`
2. `JXRC_LIBRARY_PATH` environment variable
3. Shared library placed beside `yuuka/jxrc/__init__.py`
4. `<repo>/build/` (for local development)

## Documentation & Links

- [JXRConverter README](../../README.md)
- [Yuuka (Node.js / Bun) README](../yuuka/README.md)
- [Conversion matrix](../../docs/conversion-matrix.md)
- [Dependencies](../../docs/dependencies.md)
- [Download prebuilt packages](https://github.com/craftingmod/JXRConverter/releases)

## Development

### Running Tests

After building the `jxrc` shared library in `build/`:

```powershell
$env:PYTHONPATH = "bindings/python/src"
uv run --no-project --python 3.13 -m unittest discover -s bindings/python/tests -v
```

### Building a Wheel

Assemble a self-contained `py3-none-<platform>.whl` bundling the built `jxrc` shared library and third-party license notices:

```powershell
uv run --no-project --python 3.13 tools/pack_python_wheel.py --verify
```

The generated wheel is written to `build/python/dist/`.

## License

Yuuka's original Python binding code is licensed under the [MIT License](../../LICENSE), following JXRConverter's original licensing model. Distributions containing the combined native engine are subject to [GPLv3](../../COPYING) due to GPL-licensed components.

See [NOTICE](../../NOTICE) for third-party copyright and license information.

---

<sub>
**Disclaimer:** The character artwork/logo ('hayase_yuuka.avif') is from *Blue Archive* and is copyrighted to NEXON Games Co., Ltd., NEXON Korea Corp., and Yostar, Inc. It is used purely out of personal appreciation for non-commercial purposes and is excluded from this project's MIT/GPLv3 licenses. This project is not affiliated with or endorsed by the copyright holders.
</sub>
