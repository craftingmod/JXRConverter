from __future__ import annotations

import tempfile
import unittest
from pathlib import Path
from unittest import mock

import yuuka
from yuuka import jxrc


def _fake_meta(*, encoding: str = "avif", width: int = 100, height: int = 50) -> jxrc.ConvertMeta:
    return jxrc.ConvertMeta(
        width=width,
        height=height,
        gainmap=False,
        transfer=0,
        encoding=encoding,
        skipped=False,
        color_fallback=False,
    )


def _fake_result(data: bytes = b"encoded", *, encoding: str = "avif") -> jxrc.ConvertResult:
    return jxrc.ConvertResult(data=data, meta=_fake_meta(encoding=encoding))


class TestYuukaPipeline(unittest.TestCase):
    def test_chaining_is_immutable_and_maps_options(self) -> None:
        base = yuuka.from_bytes(b"src").resize(2048)
        avif_pipe = base.avif(preset="medium", hdr="gainmap", depth=10, speed=4, chroma="444")
        jxl_pipe = base.jxl(hdr="pq", distance=1.0, effort=7, xyb=True)

        self.assertEqual(base.build_options(), {"mode": "process", "maxEdge": 2048})
        self.assertEqual(
            avif_pipe.build_options(),
            {
                "mode": "process",
                "maxEdge": 2048,
                "target": "avif-gainmap",
                "preset": "medium",
                "avifDepth": 10,
                "avifSpeed": 4,
                "avifChroma": "444",
            },
        )
        self.assertEqual(
            jxl_pipe.build_options(),
            {
                "mode": "process",
                "maxEdge": 2048,
                "target": "jxl-pq",
                "jxlDistance": 1.0,
                "jxlEffort": 7,
                "jxlXyb": True,
            },
        )

    def test_preserve_mode_is_not_overwritten_by_requires_process(self) -> None:
        pipe = yuuka.from_bytes(b"src").preserve().resize(1024).avif(hdr="pq")
        self.assertEqual(
            pipe.build_options(),
            {
                "mode": "preserve",
                "maxEdge": 1024,
                "target": "avif-pq",
            },
        )

    def test_format_helpers_and_color_options(self) -> None:
        jpeg_opts = yuuka.from_bytes(b"x").jpeg(hdr="gainmap", quality=90, progressive=True).build_options()
        self.assertEqual(
            jpeg_opts,
            {"target": "jpeg-gainmap", "quality": 90, "progressive": True},
        )

        png_opts = yuuka.from_bytes(b"x").png(hdr="hdr", depth=16, auto_bit_depth=False).build_options()
        self.assertEqual(
            png_opts,
            {"mode": "process", "target": "png-hdr", "pngDepth": 16, "autoBitDepth": False},
        )

        webp_opts = (
            yuuka.from_bytes(b"x")
            .tone_map(mapper="skiv", hdr_range_nits=1000)
            .flatten("white")
            .color_space("display-p3")
            .webp(preset="high", quality=85)
            .build_options()
        )
        self.assertEqual(
            webp_opts,
            {
                "mode": "process",
                "sdrToneMap": True,
                "sdrToneMapper": "skiv",
                "sdrHdrRangeNits": 1000,
                "transparencyBackground": "white-remove-alpha",
                "exportColorSpace": "display-p3",
                "target": "webp",
                "preset": "high",
                "quality": 85,
            },
        )

    def test_single_chain_save_uses_convert_file_fast_path(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            in_path = Path(tmp) / "in.jxr"
            out_path = Path(tmp) / "out.avif"
            in_path.write_bytes(b"fake")

            with mock.patch.object(jxrc, "convert_file", return_value=_fake_meta()) as mock_cf:
                meta = (
                    yuuka.from_file(in_path)
                    .process()
                    .resize(1024)
                    .avif(preset="medium")
                    .save(out_path, overwrite=False)
                )

            self.assertEqual(meta.encoding, "avif")
            mock_cf.assert_called_once_with(
                in_path,
                out_path,
                {
                    "mode": "process",
                    "maxEdge": 1024,
                    "target": "avif",
                    "preset": "medium",
                    "overwrite": False,
                },
            )

    def test_branching_uses_shared_session_and_context_manager_closes_it(self) -> None:
        fake_session = mock.MagicMock()
        fake_session.convert_bytes.side_effect = [
            _fake_result(b"avif-bytes", encoding="avif"),
            _fake_result(b"webp-bytes", encoding="webp"),
        ]

        with mock.patch.object(jxrc, "Session", return_value=fake_session) as mock_sess_cls:
            with yuuka.open(b"input-bytes") as img:
                a = img.process().avif().to_bytes()
                b = img.process().webp().to_bytes()

        self.assertEqual(a, b"avif-bytes")
        self.assertEqual(b, b"webp-bytes")
        mock_sess_cls.assert_called_once_with(b"input-bytes")
        self.assertEqual(fake_session.convert_bytes.call_count, 2)
        fake_session.close.assert_called_once()

    def test_animated_uses_convert_animation_bytes(self) -> None:
        fake_session = mock.MagicMock()
        fake_session.convert_animation_bytes.return_value = _fake_result(b"anim-avif")

        with mock.patch.object(jxrc, "Session", return_value=fake_session):
            with yuuka.from_bytes(b"anim-input") as img:
                data = img.animated().avif().to_bytes()

        self.assertEqual(data, b"anim-avif")
        fake_session.convert_animation_bytes.assert_called_once()

    def test_save_overwrite_false_skips_when_shared_and_file_exists(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            out_path = Path(tmp) / "existing.avif"
            out_path.write_bytes(b"keep-me")

            with yuuka.from_bytes(b"src") as img:
                meta = img.avif().save(out_path, overwrite=False)

            self.assertTrue(meta.skipped)
            self.assertEqual(out_path.read_bytes(), b"keep-me")

    def test_save_writes_atomically_from_bytes_source(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            out_path = Path(tmp) / "nested" / "out.avif"

            with mock.patch.object(jxrc, "convert_bytes", return_value=_fake_result(b"hello")):
                meta = yuuka.from_bytes(b"src").avif().save(out_path)

            self.assertEqual(meta.encoding, "avif")
            self.assertEqual(out_path.read_bytes(), b"hello")

    def test_invalid_inputs_raise_type_error(self) -> None:
        with self.assertRaises(TypeError):
            yuuka.from_bytes("not-bytes")  # type: ignore[arg-type]
        with self.assertRaises(TypeError):
            yuuka.from_file(b"not-a-path")  # type: ignore[arg-type]
        with self.assertRaises(TypeError):
            yuuka.open(12345)  # type: ignore[arg-type]


if __name__ == "__main__":
    unittest.main()
