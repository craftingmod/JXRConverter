# jxrc (Python ctypes prototype)

Minimal, zero-dependency Python 3.11+ bindings wrapping `include/jxrc/jxrc_c.h` via `ctypes`.

## Library Lookup Order

1. Explicit `jxrc.load_library(path)`
2. `JXRC_LIBRARY_PATH` environment variable
3. Shared library placed beside `jxrc/__init__.py`
4. `<repo>/build/` (for local development)

## Quickstart

```python
import jxrc

data = open("input.jxr", "rb").read()
info = jxrc.inspect_bytes(data)
print(info.width, info.height, info.format)

out = jxrc.convert_bytes(data, {"target": "avif", "mode": "process", "preset": "high"})
open("output.avif", "wb").write(out.data)
```

## Running Tests

After building the `jxrc` shared library in `build/`:

```powershell
$env:PYTHONPATH = "bindings/python/src"
uv run --no-project --python 3.13 -m unittest discover -s bindings/python/tests -v
```

## Building a Wheel

Assemble a self-contained `py3-none-<platform>.whl` bundling the built `jxrc` shared library and third-party license notices:

```powershell
uv run --no-project --python 3.13 tools/pack_python_wheel.py --verify
```

The generated wheel is written to `build/python/dist/`.
