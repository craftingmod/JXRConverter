import assert from "node:assert/strict"
import { readFileSync } from "node:fs"
import { pathToFileURL } from "node:url"

const [entry, sample] = process.argv.slice(2)
const { createConverter } = await import(pathToFileURL(entry))
const input = readFileSync(sample)
const engine = await createConverter()
try {
  const source = engine.inspect(input)
  assert.deepEqual([source.width, source.height], [3440, 1440])
  assert.throws(() => engine.convert(input, { target: "invalid" }), /Invalid target/)
  const preview = engine.preview(input, 256)
  assert.equal(preview.info.width, 256)
  assert.equal(preview.data.length, preview.info.width * preview.info.height * 4)

  // Full resolution forces heap growth beyond the initial 64 MiB.
  const jpeg = { target: "jpeg", mode: "process", sdrToneMap: true }
  const single = engine.convert(input, { ...jpeg, threads: 1 })
  const multi = engine.convert(input, { ...jpeg, threads: 4 })
  assert.deepEqual(single.data, multi.data)
  assert.equal(engine.inspect(multi.data).width, source.width)
  for (const target of ["png-hdr", "jxl-pq", "avif-pq"]) {
    const result = engine.convert(input, { target, mode: "process", maxEdge: 1024, threads: 4 })
    const info = engine.inspect(result.data)
    assert.equal(info.width, 1024)
    assert.equal(info.height, result.info.height)
    assert.equal(info.hdr, true)
  }

  // Two frames with a global palette, matching tests/c_api.cpp.
  const gif = Buffer.from(
    "47494638396102000200800000000000ffffff" +
    "21f90404050000002c0000000002000200000202845100" +
    "21f90404050000002c00000000020002000002028c51003b", "hex")
  const animation = engine.convertAnimation(gif, { target: "png", threads: 4 })
  assert.equal(engine.inspect(animation.data).animated, true)
  console.log("JXRConverter", engine.version, "Wasm smoke test passed")
} finally {
  engine.close()
}
assert.throws(() => engine.inspect(input), /closed/)
assert.throws(() => engine.convertAnimation(input), /closed/)
engine.close()

// Opt in on hosts with room for a >4 GiB shared WebAssembly memory.
if (process.env.JXRC_TEST_MEMORY64 === "1") {
  const { default: create } = await import(new URL("jxrc.mjs", pathToFileURL(entry)))
  const module = await create()
  try {
    const boundary = 2 ** 32
    const reservation = module._malloc(boundary)
    assert.ok(reservation)
    const base = module._malloc(32 + input.length)
    assert.ok(base >= boundary)
    assert.ok(module.HEAPU8.buffer instanceof SharedArrayBuffer)
    module.HEAPU8.set(input, base + 32)
    const out = BigInt(base)
    assert.equal(module._jxrc_preview_bytes(out + 32n, BigInt(input.length), 256, 0n, out), 0)
    const [data, size, meta] = new BigUint64Array(module.HEAPU8.buffer, base, 4)
    assert.ok(data >= BigInt(boundary))
    const info = JSON.parse(module.UTF8ToString(Number(meta)))
    assert.equal(info.width, 256)
    assert.equal(Number(size), info.width * info.height * 4)
    module._jxrc_free_result(out)
    module._free(base)
    module._free(reservation)
    console.log("Memory64 preview above 4 GiB passed")
  } finally {
    module.PThread.terminateAllThreads()
  }
}
