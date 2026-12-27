from __future__ import annotations

import os

from . import jxrc
from .jxrc import (
    CancelToken,
    ConvertMeta,
    ConvertResult,
    ImageInfo,
    JxrcError,
    PreviewResult,
    Status,
    abi_version,
    version,
)

from .pipeline import YuukaPipeline
from .types import BufferLike, InputLike, PathLike


def open(source: InputLike) -> YuukaPipeline:
    """Create a fluent ``YuukaPipeline`` from a file path or bytes-like buffer."""
    return YuukaPipeline(source)


def from_bytes(data: BufferLike) -> YuukaPipeline:
    """Create a fluent ``YuukaPipeline`` from ``bytes``, ``bytearray``, or ``memoryview``."""
    if not isinstance(data, (bytes, bytearray, memoryview)):
        raise TypeError(
            f"Expected bytes, bytearray, or memoryview, got {type(data).__name__}"
        )
    return YuukaPipeline(data)


def from_file(path: PathLike) -> YuukaPipeline:
    """Create a fluent ``YuukaPipeline`` from a file path."""
    if not isinstance(path, (str, os.PathLike)):
        raise TypeError(
            f"Expected str or os.PathLike, got {type(path).__name__}"
        )
    return YuukaPipeline(path)


__all__ = [
    "CancelToken",
    "ConvertMeta",
    "ConvertResult",
    "ImageInfo",
    "JxrcError",
    "PreviewResult",
    "Status",
    "YuukaPipeline",
    "abi_version",
    "from_bytes",
    "from_file",
    "jxrc",
    "open",
    "version",
]
