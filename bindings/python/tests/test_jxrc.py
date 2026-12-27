from __future__ import annotations

import struct
import tempfile
import unittest
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

from yuuka import jxrc


def make_test_bmp(width: int, height: int) -> bytes:
    row_stride = ((width * 3 + 3) // 4) * 4
    pixel_bytes = row_stride * height
    file_size = 54 + pixel_bytes
    buf = bytearray(file_size)
    buf[0:2] = b"BM"
    struct.pack_into("<I", buf, 2, file_size)
    struct.pack_into("<I", buf, 10, 54)
    struct.pack_into("<I", buf, 14, 40)
    struct.pack_into("<I", buf, 18, width)
    struct.pack_into("<I", buf, 22, height)
    struct.pack_into("<H", buf, 26, 1)
    struct.pack_into("<H", buf, 28, 24)
    struct.pack_into("<I", buf, 34, pixel_bytes)
    for y in range(height):
        for x in range(width):
            idx = 54 + y * row_stride + x * 3
            buf[idx + 0] = (x * 37 + y * 13) & 0xFF
            buf[idx + 1] = (x * 19 + y * 41) & 0xFF
            buf[idx + 2] = (x * 53 + y * 7) & 0xFF
    return bytes(buf)


def make_test_gif() -> bytes:
    return bytes(
        [
            ord("G"), ord("I"), ord("F"), ord("8"), ord("9"), ord("a"),
            2, 0, 2, 0,
            0x80, 0, 0,
            0, 0, 0,
            255, 255, 255,
            0x21, 0xFF, 0x0B, *b"NETSCAPE2.0", 3, 1, 0, 0, 0,
            0x21, 0xF9, 4, 0, 5, 0, 0, 0,
            0x2C, 0, 0, 0, 0, 2, 0, 2, 0, 0,
            2, 2, 0x84, 0x51, 0,
            0x21, 0xF9, 4, 0, 5, 0, 0, 0,
            0x2C, 0, 0, 0, 0, 2, 0, 2, 0, 0,
            2, 2, 0x8C, 0x51, 0,
            0x3B,
        ]
    )


class TestJxrcBindings(unittest.TestCase):
    @classmethod
    def setUpClass(cls) -> None:
        cls.bmp = make_test_bmp(16, 16)

    def test_version_and_abi(self) -> None:
        self.assertEqual(jxrc.abi_version(), jxrc.JXRC_C_ABI_VERSION)
        self.assertTrue(len(jxrc.version()) > 0)

    def test_inspect_bytes(self) -> None:
        info = jxrc.inspect_bytes(self.bmp)
        self.assertEqual(info.width, 16)
        self.assertEqual(info.height, 16)
        self.assertFalse(info.animated)

    def test_preview_bytes(self) -> None:
        prev = jxrc.preview_bytes(self.bmp, max_edge=8)
        self.assertEqual(prev.width, 8)
        self.assertEqual(prev.height, 8)
        self.assertEqual(len(prev.rgba), 8 * 8 * 4)
        self.assertEqual(prev.source.width, 16)
        self.assertEqual(prev.source.height, 16)

    def test_convert_bytes_and_file_parity(self) -> None:
        cases = [
            (".png", {"target": "png", "mode": "process"}),
            (".jpg", {"target": "jpeg", "mode": "process", "preset": "high"}),
            (".webp", {"target": "webp", "mode": "process", "preset": "high"}),
            (".jxl", {"target": "jxl", "mode": "process", "preset": "high"}),
            (".avif", {"target": "avif", "mode": "process", "preset": "high"}),
        ]
        with tempfile.TemporaryDirectory() as tmp:
            in_path = Path(tmp) / "input.bmp"
            in_path.write_bytes(self.bmp)
            for ext, opts in cases:
                with self.subTest(target=opts["target"]):
                    out_path = Path(tmp) / f"out{ext}"
                    file_meta = jxrc.convert_file(in_path, out_path, {**opts, "overwrite": True})
                    buf_res = jxrc.convert_bytes(self.bmp, opts)
                    self.assertEqual(buf_res.data, out_path.read_bytes())
                    self.assertEqual(buf_res.meta.width, file_meta.width)
                    self.assertEqual(buf_res.meta.height, file_meta.height)

    def test_session_reuse(self) -> None:
        with jxrc.Session(self.bmp) as sess:
            r1 = sess.convert_bytes({"target": "png", "mode": "process"})
            r2 = sess.convert_bytes({"target": "webp", "mode": "process"})
            self.assertGreater(len(r1.data), 0)
            self.assertGreater(len(r2.data), 0)

    def test_session_animation_bytes(self) -> None:
        gif = make_test_gif()
        with jxrc.Session(gif) as sess:
            res = sess.convert_animation_bytes({"target": "webp"})
            self.assertGreater(len(res.data), 12)
            self.assertEqual(res.data[:4], b"RIFF")

    def test_resize_options(self) -> None:
        r1 = jxrc.convert_bytes(
            self.bmp, {"target": "png", "mode": "process", "maxEdge": 2}
        )
        self.assertEqual((r1.meta.width, r1.meta.height), (2, 2))

        r2 = jxrc.convert_bytes(
            self.bmp, {"target": "png", "mode": "process", "maxEdge": 8}
        )
        self.assertEqual((r2.meta.width, r2.meta.height), (8, 8))

    def test_invalid_option_raises(self) -> None:
        with self.assertRaises(jxrc.JxrcError) as ctx:
            jxrc.convert_bytes(self.bmp, {"unknownKey": 123})
        self.assertEqual(ctx.exception.status, jxrc.Status.INVALID_ARG)

    def test_cancel_token(self) -> None:
        with jxrc.CancelToken() as tok:
            tok.cancel()
            with self.assertRaises(jxrc.JxrcError) as ctx:
                jxrc.convert_bytes(self.bmp, {"target": "png"}, cancel=tok)
            self.assertEqual(ctx.exception.status, jxrc.Status.CANCELLED)

    def test_parallel_convert_bytes(self) -> None:
        targets = ["png", "webp", "jpeg", "jxl"]
        with ThreadPoolExecutor(max_workers=4) as pool:
            futures = [
                pool.submit(
                    jxrc.convert_bytes,
                    self.bmp,
                    {"target": t, "mode": "process"},
                )
                for t in targets
            ]
            results = [f.result() for f in futures]
        for res in results:
            self.assertGreater(len(res.data), 0)
            self.assertEqual((res.meta.width, res.meta.height), (16, 16))

    def test_real_hdr_jxr_sample(self) -> None:
        sample_path = (
            Path(__file__).resolve().parents[3]
            / "build"
            / "_deps"
            / "jpegxr_src-src"
            / "samples"
            / "panel-hdr.jxr"
        )
        if not sample_path.is_file():
            self.skipTest("panel-hdr.jxr sample not present")

        jxr_bytes = sample_path.read_bytes()

        info = jxrc.inspect_bytes(jxr_bytes)
        self.assertTrue(info.hdr)
        self.assertGreater(info.width, 0)
        self.assertGreater(info.height, 0)
        self.assertTrue(bool(info.format))

        prev = jxrc.preview_bytes(jxr_bytes, max_edge=64)
        self.assertLessEqual(max(prev.width, prev.height), 64)
        self.assertEqual(len(prev.rgba), prev.width * prev.height * 4)

        res = jxrc.convert_bytes(
            jxr_bytes,
            {"target": "avif", "mode": "process", "maxEdge": 64, "avifSpeed": 9},
        )
        self.assertGreater(len(res.data), 16)
        self.assertIn(b"ftyp", res.data[:32])
        self.assertLessEqual(max(res.meta.width, res.meta.height), 64)


if __name__ == "__main__":
    unittest.main()
