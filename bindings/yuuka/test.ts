import assert from "node:assert/strict"
import { mkdtempSync, rmSync, writeFileSync, readFileSync } from "node:fs"
import { tmpdir } from "node:os"
import { join } from "node:path"
import yuuka, { JxrcError } from "yuuka-image"
import {
  ConversionSession,
  getBackend,
  convert as coreConvert,
  inspect as coreInspect,
  preview as corePreview,
  type ConvertOptions,
} from "yuuka-image/core"

function makeTestBmp(w: number, h: number): Buffer {
  const rowStride = ((w * 3 + 3) >> 2) << 2
  const pixelBytes = rowStride * h
  const fileSize = 54 + pixelBytes
  const buf = Buffer.alloc(fileSize)
  buf.write("BM", 0, "ascii")
  buf.writeUInt32LE(fileSize, 2)
  buf.writeUInt32LE(54, 10)
  buf.writeUInt32LE(40, 14)
  buf.writeInt32LE(w, 18)
  buf.writeInt32LE(h, 22)
  buf.writeUInt16LE(1, 26)
  buf.writeUInt16LE(24, 28)
  buf.writeUInt32LE(pixelBytes, 34)
  for (let y = 0; y < h; y++) {
    for (let x = 0; x < w; x++) {
      const i = 54 + y * rowStride + x * 3
      buf[i + 0] = (x * 37 + y * 13) & 0xff
      buf[i + 1] = (x * 19 + y * 41) & 0xff
      buf[i + 2] = (x * 53 + y * 7) & 0xff
    }
  }
  return buf
}

function makeTestGif(): Buffer {
  return Buffer.from([
    0x47, 0x49, 0x46, 0x38, 0x39, 0x61, 2, 0, 2, 0, 0x80, 0, 0, 0, 0, 0, 255, 255, 255, 0x21, 0xff,
    0x0b, 0x4e, 0x45, 0x54, 0x53, 0x43, 0x41, 0x50, 0x45, 0x32, 0x2e, 0x30, 3, 1, 0, 0, 0, 0x21,
    0xf9, 4, 0, 5, 0, 0, 0, 0x2c, 0, 0, 0, 0, 2, 0, 2, 0, 0, 2, 2, 0x84, 0x51, 0, 0x21, 0xf9, 4, 0,
    5, 0, 0, 0, 0x2c, 0, 0, 0, 0, 2, 0, 2, 0, 0, 2, 2, 0x8c, 0x51, 0, 0x3b,
  ])
}

const bunGlobal = (globalThis as { Bun?: { version: string } }).Bun
const runtime = bunGlobal ? `Bun ${bunGlobal.version}` : `Node ${process.version}`
console.log(`Running yuuka tests on ${runtime} (${yuuka.getBackend()})`)
assert.equal(getBackend(), yuuka.getBackend())
if (process.env.YUUKA_EXPECT_BACKEND) assert.equal(getBackend(), process.env.YUUKA_EXPECT_BACKEND)
if (getBackend() === "wasm") assert.ok(yuuka.getLibraryPath().endsWith("jxrc.wasm"))

assert.equal(yuuka.abiVersion(), 1)
assert.ok(yuuka.version().length > 0)
assert.ok(yuuka.concurrency() >= 1)
const prevConc = yuuka.concurrency()
assert.equal(yuuka.concurrency(2), 2)
assert.equal(yuuka.concurrency(prevConc), prevConc)

const bmp = makeTestBmp(16, 16)

// 1. Metadata & preview
const meta = await yuuka(bmp).metadata()
assert.equal(meta.width, 16)
assert.equal(meta.height, 16)

const prev = await yuuka(bmp).preview({ maxEdge: 8 })
assert.equal(prev.width, 8)
assert.equal(prev.height, 8)
assert.equal(prev.rgba.length, 8 * 8 * 4)
assert.ok(Buffer.isBuffer(prev.rgba))

// 2. Fluent conversions (toBuffer default + resolveWithObject)
const pngBuf = await yuuka(bmp).process().png().toBuffer()
assert.equal(pngBuf.subarray(0, 4).toString("hex"), "89504e47")

const jpegRes = await yuuka(bmp)
  .process()
  .jpeg({ quality: 85 })
  .toBuffer({ resolveWithObject: true })
assert.equal(jpegRes.data.subarray(0, 2).toString("hex"), "ffd8")
assert.equal(jpegRes.info.width, 16)
assert.equal(jpegRes.info.height, 16)

const webpBuf = await yuuka(bmp).process().webp({ preset: "high" }).toBuffer()
assert.equal(webpBuf.subarray(0, 4).toString("ascii"), "RIFF")

const jxlRes = await yuuka(bmp)
  .process()
  .jxl({ preset: "high" })
  .toBuffer({ resolveWithObject: true })
assert.ok(jxlRes.data.length > 0 && jxlRes.info.width === 16)

const avifRes = await yuuka(bmp)
  .process()
  .avif({ preset: "high", speed: 6 })
  .toBuffer({ resolveWithObject: true })
assert.ok(avifRes.data.length > 0 && avifRes.info.width === 16)

// 3. Auto-process mode via resize / exposure / toneMap
const resized = await yuuka(bmp)
  .resize(8)
  .exposure(0.5)
  .toneMap()
  .png()
  .toBuffer({ resolveWithObject: true })
assert.equal(resized.info.width, 8)
assert.equal(resized.info.height, 8)

// 4. clone() sharing one ConversionSession concurrently
const base = yuuka(bmp).process()
try {
  const [c1, c2, c3] = await Promise.all([
    base.clone().png().toBuffer(),
    base.clone().webp({ preset: "high" }).toBuffer(),
    base.clone().jpeg({ quality: 90 }).toBuffer(),
  ])
  assert.equal(c1.subarray(0, 4).toString("hex"), "89504e47")
  assert.equal(c2.subarray(0, 4).toString("ascii"), "RIFF")
  assert.equal(c3.subarray(0, 2).toString("hex"), "ffd8")
} finally {
  base.close()
}

// 5. File-to-File fast path & Buffer-to-File
const tempDir = mkdtempSync(join(tmpdir(), "yuuka-test-"))
try {
  const inPath = join(tempDir, "input.bmp")
  const outAvif = join(tempDir, "out.avif")
  const outPng = join(tempDir, "out.png")
  writeFileSync(inPath, bmp)

  const fMeta = await yuuka(inPath).process().avif({ preset: "high", speed: 8 }).toFile(outAvif)
  assert.equal(fMeta.width, 16)
  assert.ok(readFileSync(outAvif).length > 0)
  const skipped = await yuuka(inPath).process().png().toFile(outAvif, { overwrite: false })
  assert.equal(skipped.skipped, true)
  await assert.rejects(() => yuuka(inPath).process().png().toFile(inPath))
  assert.deepEqual(readFileSync(inPath), bmp)

  const bMeta = await yuuka(bmp).process().png().toFile(outPng)
  assert.equal(bMeta.width, 16)
  assert.equal(readFileSync(outPng).subarray(0, 4).toString("hex"), "89504e47")
} finally {
  rmSync(tempDir, { recursive: true, force: true })
}

// 6. Animation
const gif = makeTestGif()
const anim = await yuuka(gif)
  .animated()
  .webp({ preset: "high" })
  .toBuffer({ resolveWithObject: true })
assert.equal(anim.data.subarray(0, 4).toString("ascii"), "RIFF")
assert.equal(anim.info.encoding, "Animated WebP")

// 7. Error handling & AbortSignal
await assert.rejects(
  () => yuuka(bmp).options({ unknownKey: true }).png().toBuffer(),
  (err: unknown) => err instanceof JxrcError && err.code === "JXRC_ERR_INVALID_ARG",
)

const ac = new AbortController()
ac.abort()
await assert.rejects(
  () => yuuka(bmp).process().png().toBuffer({ signal: ac.signal }),
  (err: unknown) =>
    err instanceof JxrcError && err.code === "JXRC_ERR_CANCELLED" && err.name === "AbortError",
)

// 8. Low-level core API (yuuka/core)
const coreInfo = await coreInspect(bmp)
assert.equal(coreInfo.width, 16)
assert.equal(coreInfo.height, 16)

const corePrev = await corePreview(bmp, { maxEdge: 8 })
assert.equal(corePrev.width, 8)
assert.equal(corePrev.rgba.length, 8 * 8 * 4)

const corePng = await coreConvert(bmp, {
  mode: "process",
  target: "png",
  preset: "high",
})
assert.equal(corePng.data.subarray(0, 4).toString("hex"), "89504e47")

const session = await ConversionSession.create(bmp)
try {
  const s1 = await session.convert({ mode: "process", target: "png" })
  const s2 = await session.convert({ mode: "process", target: "webp" })
  assert.ok(s1.data.length > 0 && s2.data.length > 0)
} finally {
  session.close()
}

const animSession = await ConversionSession.create(gif)
try {
  const animWebp = await animSession.convertAnimation({ target: "webp" })
  assert.equal(animWebp.data.subarray(0, 4).toString("ascii"), "RIFF")
  assert.equal(animWebp.encoding, "Animated WebP")
} finally {
  animSession.close()
}
await assert.rejects(() => animSession.convert(), { code: "JXRC_SESSION_CLOSED" })

await assert.rejects(
  () => coreConvert(bmp, { unknownOption: true } as unknown as ConvertOptions),
  (err: unknown) => err instanceof JxrcError && err.code === "JXRC_ERR_INVALID_ARG",
)

if (getBackend() === "wasm") {
  const controller = new AbortController()
  const pending = coreConvert(
    makeTestBmp(1024, 512),
    { mode: "process", target: "png" },
    {
      signal: controller.signal,
    },
  )
  setTimeout(() => controller.abort(), 1)
  await assert.rejects(pending, { name: "AbortError", code: "JXRC_ERR_CANCELLED" })
  assert.equal((await coreInspect(bmp)).width, 16)
}
console.log(`All yuuka tests passed on ${runtime}!`)
