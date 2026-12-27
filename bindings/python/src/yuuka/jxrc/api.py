from __future__ import annotations

import ctypes
import json
import os
import threading
from collections.abc import Mapping
from dataclasses import dataclass
from typing import Any

from ._native import (
    JxrcBufferResult,
    consume_buffer_result,
    get_lib,
    take_c_string,
)
from .errors import JxrcError, Status

BufferLike = bytes | bytearray | memoryview
OptionsLike = Mapping[str, Any] | str | None
PathLike = str | os.PathLike[str]


def _coerce_bytes(data: BufferLike) -> bytes:
    if isinstance(data, bytes):
        return data
    if isinstance(data, (bytearray, memoryview)):
        return bytes(memoryview(data))
    raise TypeError(f"Expected bytes, bytearray, or memoryview, got {type(data).__name__}")


def _encode_options(options: OptionsLike) -> bytes | None:
    if options is None:
        return None
    if isinstance(options, str):
        return options.encode("utf-8")
    if isinstance(options, Mapping):
        return json.dumps(dict(options)).encode("utf-8")
    raise TypeError(f"Expected options mapping, str, or None, got {type(options).__name__}")


def _encode_path(path: PathLike) -> bytes:
    fs_path = os.fspath(path)
    if isinstance(fs_path, bytes):
        return fs_path
    return fs_path.encode("utf-8")


@dataclass(frozen=True, slots=True)
class ImageInfo:
    width: int
    height: int
    bits: int
    raw: bool
    gainmap: bool
    hdr: bool
    wide_gamut: bool
    format: str
    transfer: str
    primaries: str
    animated: bool
    source_primaries: str
    extended_rgb: bool
    scrgb: bool

    @classmethod
    def from_dict(cls, data: Mapping[str, Any]) -> ImageInfo:
        return cls(
            width=int(data["width"]),
            height=int(data["height"]),
            bits=int(data["bits"]),
            raw=bool(data["raw"]),
            gainmap=bool(data["gainmap"]),
            hdr=bool(data["hdr"]),
            wide_gamut=bool(data["wideGamut"]),
            format=str(data["format"]),
            transfer=str(data["transfer"]),
            primaries=str(data["primaries"]),
            animated=bool(data["animated"]),
            source_primaries=str(data["sourcePrimaries"]),
            extended_rgb=bool(data["extendedRgb"]),
            scrgb=bool(data["scrgb"]),
        )


@dataclass(frozen=True, slots=True)
class PreviewResult:
    width: int
    height: int
    rgba: bytes
    source: ImageInfo


@dataclass(frozen=True, slots=True)
class ConvertMeta:
    width: int
    height: int
    gainmap: bool
    transfer: int
    encoding: str
    skipped: bool
    color_fallback: bool

    @classmethod
    def from_dict(cls, data: Mapping[str, Any]) -> ConvertMeta:
        return cls(
            width=int(data["width"]),
            height=int(data["height"]),
            gainmap=bool(data["gainmap"]),
            transfer=int(data["transfer"]),
            encoding=str(data["encoding"]),
            skipped=bool(data["skipped"]),
            color_fallback=bool(data["colorFallback"]),
        )


@dataclass(frozen=True, slots=True)
class ConvertResult:
    data: bytes
    meta: ConvertMeta


class CancelToken:
    """Thread-safe cancellation token for in-flight JXRConverter operations."""

    def __init__(self) -> None:
        self._lib = get_lib()
        ptr = self._lib.jxrc_cancel_token_create()
        if not ptr:
            raise MemoryError("Failed to allocate jxrc_cancel_token")
        self._ptr: int | None = ptr

    @property
    def _handle(self) -> int:
        if self._ptr is None:
            raise JxrcError(Status.INVALID_ARG, "CancelToken has been closed")
        return self._ptr

    def cancel(self) -> None:
        if self._ptr is not None:
            self._lib.jxrc_cancel_token_cancel(self._ptr)

    def close(self) -> None:
        ptr = self._ptr
        if ptr is not None:
            self._ptr = None
            lib = self._lib
            if lib is not None and getattr(lib, "jxrc_cancel_token_destroy", None) is not None:
                lib.jxrc_cancel_token_destroy(ptr)

    def __enter__(self) -> CancelToken:
        return self

    def __exit__(self, exc_type: object, exc: object, tb: object) -> None:
        self.close()

    def __del__(self) -> None:
        try:
            self.close()
        except Exception:
            pass


def _optional_cancel_handle(cancel: CancelToken | None) -> int | None:
    if cancel is None:
        return None
    if not isinstance(cancel, CancelToken):
        raise TypeError(f"Expected CancelToken or None, got {type(cancel).__name__}")
    return cancel._handle


class Session:
    """Reusable decoded input session for converting one image to multiple outputs."""

    def __init__(self, data: BufferLike) -> None:
        raw = _coerce_bytes(data)
        self._lib = get_lib()
        self._lock = threading.Lock()
        sess_ptr = ctypes.c_void_p()
        err_ptr = ctypes.c_void_p()
        rc = self._lib.jxrc_session_create_bytes(
            raw, len(raw), ctypes.byref(sess_ptr), ctypes.byref(err_ptr)
        )
        err_msg = take_c_string(self._lib, err_ptr.value)
        if rc != Status.OK:
            raise JxrcError(rc, err_msg)
        self._ptr: int | None = sess_ptr.value

    def _convert(
        self,
        fn_name: str,
        options: OptionsLike = None,
        *,
        cancel: CancelToken | None = None,
    ) -> ConvertResult:
        if not self._lock.acquire(blocking=False):
            raise JxrcError(
                Status.INVALID_ARG,
                "Concurrent operation on the same Session is not allowed",
            )
        try:
            if self._ptr is None:
                raise JxrcError(Status.INVALID_ARG, "Session has been closed")
            opts_bytes = _encode_options(options)
            cancel_ptr = _optional_cancel_handle(cancel)
            res = JxrcBufferResult()
            fn = getattr(self._lib, fn_name)
            rc = fn(self._ptr, opts_bytes, cancel_ptr, ctypes.byref(res))
            payload, meta_dict = consume_buffer_result(self._lib, rc, res)
            return ConvertResult(data=payload, meta=ConvertMeta.from_dict(meta_dict))
        finally:
            self._lock.release()

    def convert_bytes(
        self, options: OptionsLike = None, *, cancel: CancelToken | None = None
    ) -> ConvertResult:
        return self._convert("jxrc_session_convert_bytes", options, cancel=cancel)

    def convert_animation_bytes(
        self, options: OptionsLike = None, *, cancel: CancelToken | None = None
    ) -> ConvertResult:
        return self._convert(
            "jxrc_session_convert_animation_bytes", options, cancel=cancel
        )

    def close(self) -> None:
        lock = getattr(self, "_lock", None)
        if lock is None:
            return
        with lock:
            ptr = self._ptr
            if ptr is not None:
                self._ptr = None
                lib = self._lib
                if lib is not None and getattr(lib, "jxrc_session_destroy", None) is not None:
                    lib.jxrc_session_destroy(ptr)

    def __enter__(self) -> Session:
        return self

    def __exit__(self, exc_type: object, exc: object, tb: object) -> None:
        self.close()

    def __del__(self) -> None:
        try:
            self.close()
        except Exception:
            pass


def abi_version() -> int:
    return int(get_lib().jxrc_c_abi_version())


def version() -> str:
    raw = get_lib().jxrc_c_version()
    if not raw:
        return ""
    return raw.decode("utf-8", errors="replace")


def inspect_bytes(data: BufferLike) -> ImageInfo:
    raw = _coerce_bytes(data)
    lib = get_lib()
    info_ptr = ctypes.c_void_p()
    err_ptr = ctypes.c_void_p()
    rc = lib.jxrc_inspect_bytes(
        raw, len(raw), ctypes.byref(info_ptr), ctypes.byref(err_ptr)
    )
    info_json = take_c_string(lib, info_ptr.value)
    err_msg = take_c_string(lib, err_ptr.value)
    if rc != Status.OK:
        raise JxrcError(rc, err_msg)
    return ImageInfo.from_dict(json.loads(info_json or "{}"))


def preview_bytes(
    data: BufferLike,
    max_edge: int = 384,
    *,
    cancel: CancelToken | None = None,
) -> PreviewResult:
    raw = _coerce_bytes(data)
    if max_edge < 0:
        raise ValueError("max_edge must be non-negative")
    lib = get_lib()
    cancel_ptr = _optional_cancel_handle(cancel)
    res = JxrcBufferResult()
    rc = lib.jxrc_preview_bytes(raw, len(raw), int(max_edge), cancel_ptr, ctypes.byref(res))
    rgba, meta_dict = consume_buffer_result(lib, rc, res)
    return PreviewResult(
        width=int(meta_dict["width"]),
        height=int(meta_dict["height"]),
        rgba=rgba,
        source=ImageInfo.from_dict(meta_dict["source"]),
    )


def convert_bytes(
    data: BufferLike,
    options: OptionsLike = None,
    *,
    cancel: CancelToken | None = None,
) -> ConvertResult:
    raw = _coerce_bytes(data)
    opts_bytes = _encode_options(options)
    cancel_ptr = _optional_cancel_handle(cancel)
    lib = get_lib()
    res = JxrcBufferResult()
    rc = lib.jxrc_convert_bytes(raw, len(raw), opts_bytes, cancel_ptr, ctypes.byref(res))
    payload, meta_dict = consume_buffer_result(lib, rc, res)
    return ConvertResult(data=payload, meta=ConvertMeta.from_dict(meta_dict))


def convert_file(
    input_path: PathLike,
    output_path: PathLike,
    options: OptionsLike = None,
) -> ConvertMeta:
    in_bytes = _encode_path(input_path)
    out_bytes = _encode_path(output_path)
    opts_bytes = _encode_options(options)
    lib = get_lib()
    meta_ptr = ctypes.c_void_p()
    err_ptr = ctypes.c_void_p()
    rc = lib.jxrc_convert_file(
        in_bytes, out_bytes, opts_bytes, ctypes.byref(meta_ptr), ctypes.byref(err_ptr)
    )
    meta_json = take_c_string(lib, meta_ptr.value)
    err_msg = take_c_string(lib, err_ptr.value)
    if rc != Status.OK:
        raise JxrcError(rc, err_msg)
    return ConvertMeta.from_dict(json.loads(meta_json or "{}"))
