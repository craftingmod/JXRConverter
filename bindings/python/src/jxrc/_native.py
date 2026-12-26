from __future__ import annotations

import ctypes
import json
import os
import sys
import threading
from pathlib import Path
from typing import Any

from .errors import JxrcError, Status

JXRC_C_ABI_VERSION = 1


class JxrcBufferResult(ctypes.Structure):
    """ctypes mirror of jxrc_buffer_result_t in include/jxrc/jxrc_c.h.

    meta_json and error are intentionally typed as c_void_p rather than
    c_char_p so ctypes preserves the raw heap pointers for jxrc_free_result.
    """

    _fields_ = [
        ("data", ctypes.POINTER(ctypes.c_uint8)),
        ("size", ctypes.c_size_t),
        ("meta_json", ctypes.c_void_p),
        ("error", ctypes.c_void_p),
    ]


_load_lock = threading.Lock()
_loaded_lib: ctypes.CDLL | None = None
_dll_dir_handles: list[Any] = []


def _candidate_filenames() -> tuple[str, ...]:
    if sys.platform == "win32":
        return ("jxrc.dll",)
    if sys.platform == "darwin":
        return ("libjxrc.0.dylib", "libjxrc.dylib")
    return ("libjxrc.so.0", "libjxrc.so")


def _discover_library() -> Path:
    env_path = os.environ.get("JXRC_LIBRARY_PATH")
    if env_path:
        p = Path(env_path).expanduser()
        if p.is_file():
            return p
        raise FileNotFoundError(
            f"JXRC_LIBRARY_PATH points to a missing file: {p}"
        )

    names = _candidate_filenames()
    here = Path(__file__).resolve().parent

    search_dirs: list[Path] = [here]
    for parent in here.parents:
        build_dir = parent / "build"
        if build_dir.is_dir():
            search_dirs.append(build_dir)
            break

    for directory in search_dirs:
        for name in names:
            candidate = directory / name
            if candidate.is_file():
                return candidate

    searched = ", ".join(str(d) for d in search_dirs)
    raise FileNotFoundError(
        f"Could not locate JXRConverter shared library ({', '.join(names)}). "
        f"Searched: {searched}. Set JXRC_LIBRARY_PATH to override."
    )


def _bind_signatures(lib: ctypes.CDLL) -> None:
    c_void_p = ctypes.c_void_p
    c_char_p = ctypes.c_char_p
    c_size_t = ctypes.c_size_t
    c_uint = ctypes.c_uint
    c_uint32 = ctypes.c_uint32
    c_int = ctypes.c_int
    POINTER = ctypes.POINTER

    lib.jxrc_c_abi_version.argtypes = []
    lib.jxrc_c_abi_version.restype = c_uint32

    lib.jxrc_c_version.argtypes = []
    lib.jxrc_c_version.restype = c_char_p

    lib.jxrc_cancel_token_create.argtypes = []
    lib.jxrc_cancel_token_create.restype = c_void_p

    lib.jxrc_cancel_token_cancel.argtypes = [c_void_p]
    lib.jxrc_cancel_token_cancel.restype = None

    lib.jxrc_cancel_token_destroy.argtypes = [c_void_p]
    lib.jxrc_cancel_token_destroy.restype = None

    lib.jxrc_inspect_bytes.argtypes = [
        c_char_p,
        c_size_t,
        POINTER(c_void_p),
        POINTER(c_void_p),
    ]
    lib.jxrc_inspect_bytes.restype = c_int

    lib.jxrc_preview_bytes.argtypes = [
        c_char_p,
        c_size_t,
        c_uint,
        c_void_p,
        POINTER(JxrcBufferResult),
    ]
    lib.jxrc_preview_bytes.restype = c_int

    lib.jxrc_convert_bytes.argtypes = [
        c_char_p,
        c_size_t,
        c_char_p,
        c_void_p,
        POINTER(JxrcBufferResult),
    ]
    lib.jxrc_convert_bytes.restype = c_int

    lib.jxrc_convert_file.argtypes = [
        c_char_p,
        c_char_p,
        c_char_p,
        POINTER(c_void_p),
        POINTER(c_void_p),
    ]
    lib.jxrc_convert_file.restype = c_int

    lib.jxrc_session_create_bytes.argtypes = [
        c_char_p,
        c_size_t,
        POINTER(c_void_p),
        POINTER(c_void_p),
    ]
    lib.jxrc_session_create_bytes.restype = c_int

    lib.jxrc_session_convert_bytes.argtypes = [
        c_void_p,
        c_char_p,
        c_void_p,
        POINTER(JxrcBufferResult),
    ]
    lib.jxrc_session_convert_bytes.restype = c_int

    lib.jxrc_session_convert_animation_bytes.argtypes = [
        c_void_p,
        c_char_p,
        c_void_p,
        POINTER(JxrcBufferResult),
    ]
    lib.jxrc_session_convert_animation_bytes.restype = c_int

    lib.jxrc_session_destroy.argtypes = [c_void_p]
    lib.jxrc_session_destroy.restype = None

    lib.jxrc_free_buffer.argtypes = [c_void_p]
    lib.jxrc_free_buffer.restype = None

    lib.jxrc_free_string.argtypes = [c_void_p]
    lib.jxrc_free_string.restype = None

    lib.jxrc_free_result.argtypes = [POINTER(JxrcBufferResult)]
    lib.jxrc_free_result.restype = None


def load_library(path: str | os.PathLike[str] | None = None) -> ctypes.CDLL:
    """Explicitly load the JXRConverter shared library and cache it."""
    global _loaded_lib
    with _load_lock:
        if _loaded_lib is not None and path is None:
            return _loaded_lib

        lib_path = Path(path).expanduser() if path is not None else _discover_library()
        if not lib_path.is_file():
            raise FileNotFoundError(f"JXRConverter shared library not found: {lib_path}")

        if sys.platform == "win32" and hasattr(os, "add_dll_directory"):
            _dll_dir_handles.append(os.add_dll_directory(str(lib_path.parent.resolve())))

        lib = ctypes.CDLL(str(lib_path))
        _bind_signatures(lib)

        abi = int(lib.jxrc_c_abi_version())
        if abi != JXRC_C_ABI_VERSION:
            raise RuntimeError(
                f"Incompatible JXRConverter C ABI version: expected {JXRC_C_ABI_VERSION}, got {abi}"
            )

        _loaded_lib = lib
        return lib


def get_lib() -> ctypes.CDLL:
    if _loaded_lib is not None:
        return _loaded_lib
    return load_library()


def take_c_string(lib: ctypes.CDLL, ptr: int | None) -> str | None:
    if not ptr:
        return None
    try:
        return ctypes.string_at(ptr).decode("utf-8", errors="replace")
    finally:
        lib.jxrc_free_string(ptr)


def consume_buffer_result(
    lib: ctypes.CDLL, status_code: int, res: JxrcBufferResult
) -> tuple[bytes, dict[str, Any]]:
    try:
        if status_code != Status.OK:
            err_msg = None
            if res.error:
                err_msg = ctypes.string_at(res.error).decode("utf-8", errors="replace")
            raise JxrcError(status_code, err_msg)

        meta_dict: dict[str, Any] = {}
        if res.meta_json:
            meta_str = ctypes.string_at(res.meta_json).decode("utf-8", errors="replace")
            meta_dict = json.loads(meta_str) if meta_str else {}

        if res.data and res.size > 0:
            payload = ctypes.string_at(res.data, res.size)
        else:
            payload = b""

        return payload, meta_dict
    finally:
        lib.jxrc_free_result(ctypes.byref(res))
