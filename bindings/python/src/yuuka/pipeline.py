from __future__ import annotations

import copy
import os
import tempfile
import threading
from collections.abc import Mapping
from pathlib import Path
from typing import Any

from . import jxrc
from .jxrc import (
    CancelToken,
    ConvertMeta,
    ConvertResult,
    ImageInfo,
    JxrcError,
    PreviewResult,
    Session,
    Status,
)

from .types import (
    AvifChroma,
    AvifHdr,
    BitDepth,
    BufferLike,
    ExportColorSpace,
    FlattenBackground,
    FlipMode,
    GainMapChannels,
    GainMapJxlMode,
    GainMapReconstruction,
    InputLike,
    JpegHdr,
    JxlHdr,
    PathLike,
    PngDepth,
    PngHdr,
    Preset,
    RawHdrMode,
    RawWhiteBalance,
    RotateDegrees,
    SdrColorMapping,
    SdrToneMapper,
    TransparencyBackground,
)


def _coerce_bytes(data: BufferLike) -> bytes:
    if isinstance(data, bytes):
        return data
    if isinstance(data, (bytearray, memoryview)):
        return bytes(memoryview(data))
    raise TypeError(
        f"Expected bytes, bytearray, or memoryview, got {type(data).__name__}"
    )


def _coerce_source(source: InputLike) -> tuple[bytes | None, Path | None]:
    if isinstance(source, (str, os.PathLike)):
        fs_path = os.fspath(source)
        if isinstance(fs_path, bytes):
            return None, Path(os.fsdecode(fs_path))
        return None, Path(fs_path)
    if isinstance(source, (bytes, bytearray, memoryview)):
        return _coerce_bytes(source), None
    raise TypeError(
        f"Expected file path, bytes, bytearray, or memoryview, got {type(source).__name__}"
    )


def _skipped_meta() -> ConvertMeta:
    return ConvertMeta(
        width=0,
        height=0,
        gainmap=False,
        transfer=0,
        encoding="",
        skipped=True,
        color_fallback=False,
    )


class _SharedSource:
    """Thread-safe lazy input bytes and reusable jxrc.Session owner."""

    def __init__(self, data: bytes | None, path: Path | None) -> None:
        self._bytes = data
        self._path = path
        self._session: Session | None = None
        self._lock = threading.Lock()
        self._shared = False
        self._closed = False

    @property
    def path(self) -> Path | None:
        return self._path

    @property
    def shared(self) -> bool:
        return self._shared

    def mark_shared(self) -> None:
        self._shared = True

    def get_bytes(self) -> bytes:
        with self._lock:
            if self._bytes is not None:
                return self._bytes
            if self._path is None:
                raise JxrcError(Status.INVALID_ARG, "No input source available")
            self._bytes = self._path.read_bytes()
            return self._bytes

    def _ensure_session_unlocked(self) -> Session:
        if self._closed:
            raise JxrcError(Status.INVALID_ARG, "Pipeline session has been closed")
        if self._session is None:
            if self._bytes is None:
                if self._path is None:
                    raise JxrcError(Status.INVALID_ARG, "No input source available")
                self._bytes = self._path.read_bytes()
            self._session = jxrc.Session(self._bytes)
        return self._session

    def convert_with_session(
        self,
        options: dict[str, Any],
        *,
        animated: bool,
        cancel: CancelToken | None,
    ) -> ConvertResult:
        with self._lock:
            session = self._ensure_session_unlocked()
            if animated:
                return session.convert_animation_bytes(options, cancel=cancel)
            return session.convert_bytes(options, cancel=cancel)

    def close(self) -> None:
        with self._lock:
            self._closed = True
            if self._session is not None:
                self._session.close()
                self._session = None


class YuukaPipeline:
    """Immutable fluent image conversion pipeline backed by ``jxrc``.

    Every transformation method returns a new ``YuukaPipeline`` sharing the
    same underlying input source (and lazy ``jxrc.Session``), so pipelines can
    safely branch without mutating each other.

    Use as a context manager (``with yuuka.open(src) as img:``) to release any
    cached decoding session eagerly.
    """

    def __init__(
        self,
        source: InputLike,
        *,
        _shared_source: _SharedSource | None = None,
        _opts: dict[str, Any] | None = None,
        _mode_explicit: bool = False,
        _animated_mode: bool = False,
    ) -> None:
        if _shared_source is not None:
            self._source = _shared_source
        else:
            data, path = _coerce_source(source)
            self._source = _SharedSource(data, path)
        self._opts: dict[str, Any] = _opts if _opts is not None else {}
        self._mode_explicit = _mode_explicit
        self._animated_mode = _animated_mode
        self._has_derived = False

    def _derive(
        self,
        updates: Mapping[str, Any] | None = None,
        *,
        remove: tuple[str, ...] = (),
        requires_process: bool = False,
        mode_explicit: bool | None = None,
        animated_mode: bool | None = None,
        force_shared: bool = False,
    ) -> YuukaPipeline:
        next_opts = copy.deepcopy(self._opts)
        for key in remove:
            next_opts.pop(key, None)
        if updates:
            next_opts.update(updates)
        next_mode_explicit = (
            self._mode_explicit if mode_explicit is None else mode_explicit
        )
        if requires_process and not next_mode_explicit:
            next_opts["mode"] = "process"
        next_animated = (
            self._animated_mode if animated_mode is None else animated_mode
        )
        if force_shared or self._has_derived:
            self._source.mark_shared()
        self._has_derived = True
        return YuukaPipeline(
            b"",
            _shared_source=self._source,
            _opts=next_opts,
            _mode_explicit=next_mode_explicit,
            _animated_mode=next_animated,
        )

    def build_options(self) -> dict[str, Any]:
        """Return a copy of the JSON options dict that will be passed to ``jxrc``."""
        return copy.deepcopy(self._opts)

    def clone(self) -> YuukaPipeline:
        """Return an independent copy sharing the same decoded input source."""
        return self._derive(force_shared=True)

    def close(self) -> None:
        """Release any cached ``jxrc.Session`` owned by this pipeline's source."""
        self._source.close()

    def __enter__(self) -> YuukaPipeline:
        self._source.mark_shared()
        return self

    def __exit__(self, exc_type: object, exc: object, tb: object) -> None:
        self.close()

    # ------------------------------------------------------------------
    # Pipeline mode & geometry
    # ------------------------------------------------------------------

    def preserve(self) -> YuukaPipeline:
        """Preserve source data/encoding where possible."""
        return self._derive({"mode": "preserve"}, mode_explicit=True)

    def process(self) -> YuukaPipeline:
        """Run through the full float32 linear-light processing pipeline."""
        return self._derive({"mode": "process"}, mode_explicit=True)

    def animated(self, enabled: bool = True) -> YuukaPipeline:
        """Enable or disable animated image sequence conversion."""
        return self._derive(animated_mode=bool(enabled))

    def crop(
        self,
        spec: str | Mapping[str, int] | None = None,
        *,
        left: int | None = None,
        top: int | None = None,
        width: int | None = None,
        height: int | None = None,
    ) -> YuukaPipeline:
        """Crop in EXIF-normalized coordinates before rotate, flip, and resize.

        Pass a ``"WxH+X+Y"`` string, a mapping with ``left``/``top``/``width``/``height``,
        or keyword arguments. Calling with no arguments clears any crop.
        """
        if spec is None and all(v is None for v in (left, top, width, height)):
            return self._derive(remove=("crop",))
        if spec is not None:
            if any(v is not None for v in (left, top, width, height)):
                raise ValueError("Pass either a crop spec or left/top/width/height keyword arguments, not both")
            value: str | dict[str, int] = spec if isinstance(spec, str) else dict(spec)
            return self._derive({"crop": value}, requires_process=True)
        if width is None or height is None:
            raise ValueError("width and height are required when cropping by keyword arguments")
        return self._derive(
            {
                "crop": {
                    "left": 0 if left is None else left,
                    "top": 0 if top is None else top,
                    "width": width,
                    "height": height,
                }
            },
            requires_process=True,
        )

    def rotate(self, degrees: RotateDegrees | None = None) -> YuukaPipeline:
        """Rotate clockwise by 0, 90, 180, or 270 degrees (applied after crop, before flip)."""
        if degrees is None or degrees == 0:
            return self._derive(remove=("rotate",))
        return self._derive({"rotate": degrees}, requires_process=True)

    def flip(self, mode: FlipMode | None = None) -> YuukaPipeline:
        """Flip horizontally, vertically, or both (applied after crop and rotate)."""
        if mode is None or mode == "none":
            return self._derive(remove=("flip",))
        return self._derive({"flip": mode}, requires_process=True)

    def _apply_resize(
        self,
        max_edge: int | str | None,
        *,
        max_width: int | None,
        max_height: int | None,
        max_resolution: int | str | None,
        edge_key: str,
        width_key: str,
        height_key: str,
        resolution_key: str,
    ) -> YuukaPipeline:
        updates: dict[str, Any] = {}
        remove: list[str] = []

        if max_edge is None:
            remove.append(edge_key)
        else:
            updates[edge_key] = max_edge
            remove.extend((width_key, height_key, resolution_key))

        if max_edge is None:
            if max_width is None:
                remove.append(width_key)
            else:
                updates[width_key] = max_width
            if max_height is None:
                remove.append(height_key)
            else:
                updates[height_key] = max_height
            if max_resolution is None:
                remove.append(resolution_key)
            else:
                updates[resolution_key] = max_resolution

        active = bool(updates)
        return self._derive(
            updates,
            remove=tuple(remove),
            requires_process=active,
        )

    def resize_before(
        self,
        max_edge: int | str | None = None,
        *,
        max_width: int | None = None,
        max_height: int | None = None,
        max_resolution: int | str | None = None,
    ) -> YuukaPipeline:
        """Constrain dimensions during decode/prepare. Calling with no arguments clears limits."""
        return self._apply_resize(
            max_edge,
            max_width=max_width,
            max_height=max_height,
            max_resolution=max_resolution,
            edge_key="maxEdge",
            width_key="maxWidth",
            height_key="maxHeight",
            resolution_key="maxResolution",
        )

    def resize_after(
        self,
        max_edge: int | str | None = None,
        *,
        max_width: int | None = None,
        max_height: int | None = None,
        max_resolution: int | str | None = None,
    ) -> YuukaPipeline:
        """Constrain output dimensions after tone mapping, preserving cached float32 pixels."""
        return self._apply_resize(
            max_edge,
            max_width=max_width,
            max_height=max_height,
            max_resolution=max_resolution,
            edge_key="postMaxEdge",
            width_key="postMaxWidth",
            height_key="postMaxHeight",
            resolution_key="postMaxResolution",
        )

    def resize(
        self,
        max_edge: int | str | None = None,
        *,
        max_width: int | None = None,
        max_height: int | None = None,
        max_resolution: int | str | None = None,
    ) -> YuukaPipeline:
        """Alias for ``resize_before``."""
        return self.resize_before(
            max_edge,
            max_width=max_width,
            max_height=max_height,
            max_resolution=max_resolution,
        )

    def exposure(self, stops: float) -> YuukaPipeline:
        """Adjust exposure in stops."""
        return self._derive({"exposure": stops}, requires_process=True)

    def saturation(self, factor: float) -> YuukaPipeline:
        """Adjust linear-light luminance-preserving saturation (0..4; 1 = unchanged, 0 = grayscale)."""
        return self._derive({"saturation": factor}, requires_process=True)

    def tone_map(
        self,
        enabled: bool = True,
        *,
        mapper: SdrToneMapper | None = None,
        color_mapping: SdrColorMapping | None = None,
        shadows: float | None = None,
        midtones: float | None = None,
        highlights: float | None = None,
        shoulder: float | None = None,
        hdr_range_nits: float | None = None,
        auto_tone_curve: bool | None = None,
        auto_hdr_range: bool | None = None,
    ) -> YuukaPipeline:
        """Configure HDR-to-SDR tone mapping."""
        if not enabled:
            return self._derive({"sdrToneMap": False})

        updates: dict[str, Any] = {"sdrToneMap": True}
        if mapper is not None:
            updates["sdrToneMapper"] = mapper
        if color_mapping is not None:
            updates["sdrColorMapping"] = color_mapping
        if shadows is not None:
            updates["sdrShadows"] = shadows
        if midtones is not None:
            updates["sdrMidtones"] = midtones
        if highlights is not None:
            updates["sdrHighlights"] = highlights
        if shoulder is not None:
            updates["sdrShoulder"] = shoulder
        if hdr_range_nits is not None:
            updates["sdrHdrRangeNits"] = hdr_range_nits
        if auto_tone_curve is not None:
            updates["sdrAutoToneCurve"] = auto_tone_curve
        if auto_hdr_range is not None:
            updates["sdrAutoHdrRange"] = auto_hdr_range
        return self._derive(updates, requires_process=True)

    # ------------------------------------------------------------------
    # Color management & alpha
    # ------------------------------------------------------------------

    def color_space(self, color_space: ExportColorSpace) -> YuukaPipeline:
        """Set the export color space policy."""
        return self._derive({"exportColorSpace": color_space})

    def srgb_clamp(self, enabled: bool = True) -> YuukaPipeline:
        """Enable or disable sRGB gamut clamping."""
        return self._derive(
            {"srgbClamp": bool(enabled)}, requires_process=bool(enabled)
        )

    def extended_bt2020(self, enabled: bool = True) -> YuukaPipeline:
        """Enable or disable extended BT.2020 range."""
        return self._derive(
            {"extendedBt2020": bool(enabled)}, requires_process=not enabled
        )

    def convert_gamut(self, enabled: bool = True) -> YuukaPipeline:
        """Enable or disable color gamut conversion."""
        return self._derive({"convertGamut": bool(enabled)})

    def flatten(self, background: FlattenBackground = "black") -> YuukaPipeline:
        """Flatten alpha channel onto a solid white or black background."""
        if background == "white":
            bg: TransparencyBackground = "white-remove-alpha"
        elif background == "black":
            bg = "black-remove-alpha"
        else:
            raise JxrcError(
                Status.INVALID_ARG,
                f"Invalid flatten background: {background!r}",
            )
        return self._derive(
            {"transparencyBackground": bg}, requires_process=True
        )

    def transparency_background(
        self, background: TransparencyBackground
    ) -> YuukaPipeline:
        """Set transparency background handling."""
        return self._derive({"transparencyBackground": background})

    def keep_exif(self, enabled: bool = True) -> YuukaPipeline:
        """Preserve or strip EXIF metadata."""
        return self._derive({"keepExif": bool(enabled)})

    def jpeg_transcoding(
        self, enabled: bool = True, *, fallback: bool | None = None
    ) -> YuukaPipeline:
        """Enable or disable lossless JPEG transcoding where applicable."""
        updates: dict[str, Any] = {"jpegTranscoding": bool(enabled)}
        if fallback is not None:
            updates["jpegTranscodingFallback"] = bool(fallback)
        return self._derive(updates)

    def raw(
        self,
        *,
        hdr_mode: RawHdrMode | None = None,
        exposure: float | None = None,
        white_balance: RawWhiteBalance | None = None,
        kelvin: float | None = None,
        highlight_stops: float | None = None,
        shoulder: float | None = None,
        target_nits: float | None = None,
        shadows: float | None = None,
        midtones: float | None = None,
        highlights: float | None = None,
        camera_look: bool | None = None,
        linear_hdr: bool | None = None,
        auto_exposure: bool | None = None,
        auto_exposure_protect_highlights: bool | None = None,
    ) -> YuukaPipeline:
        """Configure camera RAW rendering controls."""
        prev = self._opts.get("raw")
        merged: dict[str, Any] = dict(prev) if isinstance(prev, Mapping) else {}
        mapping: dict[str, Any] = {
            "hdrMode": hdr_mode,
            "exposure": exposure,
            "whiteBalance": white_balance,
            "kelvin": kelvin,
            "highlightStops": highlight_stops,
            "shoulder": shoulder,
            "targetNits": target_nits,
            "shadows": shadows,
            "midtones": midtones,
            "highlights": highlights,
            "cameraLook": camera_look,
            "linearHdr": linear_hdr,
            "autoExposure": auto_exposure,
            "autoExposureProtectHighlights": auto_exposure_protect_highlights,
        }
        for key, value in mapping.items():
            if value is not None:
                merged[key] = value
        return self._derive({"raw": merged}, requires_process=True)

    def gain_map(
        self,
        *,
        reconstruction: GainMapReconstruction | None = None,
        scale: float | None = None,
        distance: float | None = None,
        quality: int | None = None,
        depth: BitDepth | None = None,
        channels: GainMapChannels | None = None,
        jxl_mode: GainMapJxlMode | None = None,
    ) -> YuukaPipeline:
        """Configure ISO 21496-1 / Ultra HDR Gain Map encoding."""
        updates: dict[str, Any] = {}
        if reconstruction is not None:
            updates["gainMapReconstruction"] = reconstruction

        gm_fields: dict[str, Any] = {
            "scale": scale,
            "distance": distance,
            "quality": quality,
            "depth": depth,
            "channels": channels,
            "jxlMode": jxl_mode,
        }
        non_null = {k: v for k, v in gm_fields.items() if v is not None}
        requires_process = False
        if non_null:
            prev = self._opts.get("gainMap")
            merged: dict[str, Any] = dict(prev) if isinstance(prev, Mapping) else {}
            merged.update(non_null)
            updates["gainMap"] = merged
            requires_process = True

        return self._derive(updates, requires_process=requires_process)

    def threads(self, count: int) -> YuukaPipeline:
        """Set worker thread count for this conversion."""
        return self._derive({"threads": int(count)})

    def options(self, raw_options: Mapping[str, Any] | None = None, /, **kwargs: Any) -> YuukaPipeline:
        """Escape hatch to merge raw ``jxrc`` JSON options."""
        merged: dict[str, Any] = {}
        if raw_options is not None:
            merged.update(raw_options)
        merged.update(kwargs)
        mode_explicit = True if "mode" in merged else None
        return self._derive(merged, mode_explicit=mode_explicit)

    # ------------------------------------------------------------------
    # Output formats
    # ------------------------------------------------------------------

    def avif(
        self,
        *,
        hdr: AvifHdr = "sdr",
        preset: Preset | None = None,
        quality: int | None = None,
        depth: BitDepth | None = None,
        speed: int | None = None,
        chroma: AvifChroma | None = None,
        downsize_gainmap: bool | None = None,
        progressive: bool | None = None,
    ) -> YuukaPipeline:
        """Encode output as AVIF."""
        if hdr is False or hdr == "sdr":
            target = "avif"
        elif hdr in ("pq", "hlg", "gainmap"):
            target = f"avif-{hdr}"
        else:
            raise JxrcError(Status.INVALID_ARG, f"Invalid avif hdr mode: {hdr!r}")

        updates: dict[str, Any] = {"target": target}
        if preset is not None:
            updates["preset"] = preset
        if quality is not None:
            updates["quality"] = quality
        if downsize_gainmap is not None:
            updates["downsizeGainmap"] = downsize_gainmap
        if depth is not None:
            updates["avifDepth"] = depth
        if speed is not None:
            updates["avifSpeed"] = speed
        if chroma is not None:
            updates["avifChroma"] = chroma
        if progressive is not None:
            updates["progressive"] = progressive
        return self._derive(updates, requires_process=hdr in ("pq", "hlg"))

    def jxl(
        self,
        *,
        hdr: JxlHdr = "sdr",
        preset: Preset | None = None,
        quality: int | None = None,
        distance: float | None = None,
        effort: int | None = None,
        xyb: bool | None = None,
        downsize_gainmap: bool | None = None,
        jpeg_transcoding: bool | None = None,
        jpeg_transcoding_fallback: bool | None = None,
        progressive: bool | None = None,
    ) -> YuukaPipeline:
        """Encode output as JPEG XL."""
        if hdr is False or hdr == "sdr":
            target = "jxl"
        elif hdr in ("linear", "scrgb", "pq", "hlg", "gainmap"):
            target = f"jxl-{hdr}"
        else:
            raise JxrcError(Status.INVALID_ARG, f"Invalid jxl hdr mode: {hdr!r}")

        updates: dict[str, Any] = {"target": target}
        if preset is not None:
            updates["preset"] = preset
        if quality is not None:
            updates["quality"] = quality
        if downsize_gainmap is not None:
            updates["downsizeGainmap"] = downsize_gainmap
        if distance is not None:
            updates["jxlDistance"] = distance
        if effort is not None:
            updates["jxlEffort"] = effort
        if xyb is not None:
            updates["jxlXyb"] = xyb
        if jpeg_transcoding is not None:
            updates["jpegTranscoding"] = jpeg_transcoding
        if jpeg_transcoding_fallback is not None:
            updates["jpegTranscodingFallback"] = jpeg_transcoding_fallback
        if progressive is not None:
            updates["progressive"] = progressive
        return self._derive(
            updates, requires_process=hdr in ("pq", "hlg", "gainmap")
        )

    def jpeg(
        self,
        *,
        hdr: JpegHdr = "sdr",
        preset: Preset | None = None,
        quality: int | None = None,
        downsize_gainmap: bool | None = None,
        progressive: bool | None = None,
    ) -> YuukaPipeline:
        """Encode output as JPEG."""
        if hdr is False or hdr == "sdr":
            target = "jpeg"
        elif hdr == "gainmap":
            target = "jpeg-gainmap"
        else:
            raise JxrcError(Status.INVALID_ARG, f"Invalid jpeg hdr mode: {hdr!r}")

        updates: dict[str, Any] = {"target": target}
        if preset is not None:
            updates["preset"] = preset
        if quality is not None:
            updates["quality"] = quality
        if downsize_gainmap is not None:
            updates["downsizeGainmap"] = downsize_gainmap
        if progressive is not None:
            updates["progressive"] = progressive
        return self._derive(updates)

    def png(
        self,
        *,
        hdr: PngHdr = "sdr",
        depth: PngDepth | None = None,
        auto_bit_depth: bool | None = None,
    ) -> YuukaPipeline:
        """Encode output as PNG."""
        if hdr is False or hdr == "sdr":
            target = "png"
        elif hdr in ("pq", "hdr"):
            target = "png-hdr"
        elif hdr == "hlg":
            target = "png-hlg"
        else:
            raise JxrcError(Status.INVALID_ARG, f"Invalid png hdr mode: {hdr!r}")

        updates: dict[str, Any] = {"target": target}
        if depth is not None:
            updates["pngDepth"] = depth
        if auto_bit_depth is not None:
            updates["autoBitDepth"] = auto_bit_depth
        return self._derive(
            updates, requires_process=hdr in ("pq", "hdr", "hlg")
        )

    def webp(
        self,
        *,
        preset: Preset | None = None,
        quality: int | None = None,
    ) -> YuukaPipeline:
        """Encode output as WebP."""
        updates: dict[str, Any] = {"target": "webp"}
        if preset is not None:
            updates["preset"] = preset
        if quality is not None:
            updates["quality"] = quality
        return self._derive(updates)

    # ------------------------------------------------------------------
    # Execution & inspection
    # ------------------------------------------------------------------

    def metadata(self) -> ImageInfo:
        """Inspect source image metadata."""
        return jxrc.inspect_bytes(self._source.get_bytes())

    def preview(
        self,
        max_edge: int = 384,
        *,
        cancel: CancelToken | None = None,
    ) -> PreviewResult:
        """Decode an RGBA preview of the source image."""
        return jxrc.preview_bytes(
            self._source.get_bytes(), max_edge=max_edge, cancel=cancel
        )

    def to_result(self, *, cancel: CancelToken | None = None) -> ConvertResult:
        """Run conversion and return ``ConvertResult(data=bytes, meta=ConvertMeta)``."""
        final_opts = self.build_options()
        if self._source.shared or self._animated_mode:
            return self._source.convert_with_session(
                final_opts,
                animated=self._animated_mode,
                cancel=cancel,
            )
        return jxrc.convert_bytes(
            self._source.get_bytes(), final_opts, cancel=cancel
        )

    def to_bytes(self, *, cancel: CancelToken | None = None) -> bytes:
        """Run conversion and return the encoded output bytes."""
        return self.to_result(cancel=cancel).data

    def save(
        self,
        output_path: PathLike,
        *,
        overwrite: bool = True,
        cancel: CancelToken | None = None,
    ) -> ConvertMeta:
        """Run conversion and write the result atomically to ``output_path``."""
        out_str = os.fspath(output_path)
        if isinstance(out_str, bytes):
            out_str = os.fsdecode(out_str)
        if not out_str:
            raise JxrcError(
                Status.INVALID_ARG, "output_path must be a non-empty path"
            )
        out_path = Path(out_str)

        in_path = self._source.path
        if (
            in_path is not None
            and not self._source.shared
            and not self._animated_mode
            and cancel is None
        ):
            final_opts = self.build_options()
            final_opts["overwrite"] = bool(overwrite)
            return jxrc.convert_file(in_path, out_path, final_opts)

        if not overwrite and out_path.exists():
            return _skipped_meta()

        result = self.to_result(cancel=cancel)
        out_path.parent.mkdir(parents=True, exist_ok=True)
        fd, tmp_name = tempfile.mkstemp(
            prefix=".yuuka-", suffix=".tmp", dir=str(out_path.parent)
        )
        tmp_path = Path(tmp_name)
        try:
            with os.fdopen(fd, "wb") as f:
                f.write(result.data)
            os.replace(tmp_path, out_path)
        except Exception:
            try:
                tmp_path.unlink(missing_ok=True)
            except OSError:
                pass
            raise
        return result.meta
