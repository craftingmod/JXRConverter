from __future__ import annotations

import os
from typing import Literal

BufferLike = bytes | bytearray | memoryview
PathLike = str | os.PathLike[str]
InputLike = BufferLike | PathLike

Preset = Literal["lossless", "high", "medium", "low", "custom"]
RotateDegrees = Literal[0, 90, 180, 270]
FlipMode = Literal["none", "horizontal", "vertical", "both", "h", "v"]
AvifChroma = Literal["auto", "444", "420", "422"]
AvifHdr = Literal[False, "sdr", "pq", "hlg", "gainmap"]
JxlHdr = Literal[False, "sdr", "linear", "scrgb", "pq", "hlg", "gainmap"]
JpegHdr = Literal[False, "sdr", "gainmap"]
PngHdr = Literal[False, "sdr", "pq", "hdr", "hlg"]
BitDepth = Literal[8, 10, 12]
PngDepth = Literal[8, 16]

ExportColorSpace = Literal["auto", "preserve", "srgb", "display-p3", "bt2020"]
TransparencyBackground = Literal[
    "white", "black", "white-remove-alpha", "black-remove-alpha"
]
FlattenBackground = Literal["white", "black"]
GainMapReconstruction = Literal["off", "auto", "full"]
GainMapChannels = Literal["auto", "rgb", "mono"]
GainMapJxlMode = Literal["auto", "modular", "xyb-vardct", "non-xyb-vardct"]

SdrToneMapper = Literal[
    "reinhard",
    "extended-reinhard",
    "logarithmic",
    "skiv",
    "skiv-custom",
    "skiv-manual",
    "mpcvr",
]
SdrColorMapping = Literal["max-rgb", "luminance", "per-channel", "ictcp"]

RawHdrMode = Literal["source", "boost", "custom"]
RawWhiteBalance = (
    Literal[
        "camera",
        "auto",
        "daylight",
        "cloudy",
        "shade",
        "tungsten",
        "fluorescent",
        "flash",
        "kelvin",
    ]
    | int
    | float
)
