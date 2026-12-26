from __future__ import annotations

from enum import IntEnum


class Status(IntEnum):
    """Status codes matching jxrc_status_t in include/jxrc/jxrc_c.h."""

    OK = 0
    INVALID_ARG = 1
    CANCELLED = 2
    IO = 3
    CODEC = 4
    OOM = 5
    INTERNAL = 6


_STATUS_CODE_NAMES: dict[int, str] = {
    Status.OK: "JXRC_OK",
    Status.INVALID_ARG: "JXRC_ERR_INVALID_ARG",
    Status.CANCELLED: "JXRC_ERR_CANCELLED",
    Status.IO: "JXRC_ERR_IO",
    Status.CODEC: "JXRC_ERR_CODEC",
    Status.OOM: "JXRC_ERR_OOM",
    Status.INTERNAL: "JXRC_ERR_INTERNAL",
}


class JxrcError(RuntimeError):
    """Exception raised when a JXRConverter C API call returns a non-OK status."""

    def __init__(self, status: int | Status, message: str | None = None) -> None:
        try:
            self.status = Status(status)
        except ValueError:
            self.status = Status.INTERNAL
        self.code = _STATUS_CODE_NAMES.get(self.status, "JXRC_ERR_INTERNAL")
        detail = message or "Unknown JXRConverter error"
        super().__init__(f"{self.code}: {detail}")
