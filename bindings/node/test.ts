import assert from 'node:assert/strict';
import {
  version,
  abiVersion,
  getLibraryPath,
  getAddonPath,
  inspect,
  preview,
  convert,
  ConversionSession,
  type ConvertOptions,
  type Target,
} from './dist/index.js';

function makeTestBmp(w: number, h: number): Buffer {
  const rowStride = ((w * 3 + 3) >> 2) << 2;
  const pixelBytes = rowStride * h;
  const fileSize = 54 + pixelBytes;
  const buf = Buffer.alloc(fileSize);
  buf.write('BM', 0, 'ascii');
  buf.writeUInt32LE(fileSize, 2);
  buf.writeUInt32LE(54, 10);
  buf.writeUInt32LE(40, 14);
  buf.writeInt32LE(w, 18);
  buf.writeInt32LE(h, 22);
  buf.writeUInt16LE(1, 26);
  buf.writeUInt16LE(24, 28);
  buf.writeUInt32LE(pixelBytes, 34);
  for (let y = 0; y < h; y++) {
    for (let x = 0; x < w; x++) {
      const i = 54 + y * rowStride + x * 3;
      buf[i + 0] = (x * 37 + y * 13) & 0xff;
      buf[i + 1] = (x * 19 + y * 41) & 0xff;
      buf[i + 2] = (x * 53 + y * 7) & 0xff;
    }
  }
  return buf;
}

function makeTestGif(): Buffer {
  return Buffer.from([
    0x47, 0x49, 0x46, 0x38, 0x39, 0x61,
    2, 0, 2, 0,
    0x80, 0, 0,
    0, 0, 0,
    255, 255, 255,
    0x21, 0xff, 0x0b, 0x4e, 0x45, 0x54, 0x53, 0x43, 0x41, 0x50, 0x45, 0x32, 0x2e, 0x30, 3, 1, 0, 0, 0,
    0x21, 0xf9, 4, 0, 5, 0, 0, 0,
    0x2c, 0, 0, 0, 0, 2, 0, 2, 0, 0,
    2, 2, 0x84, 0x51, 0,
    0x21, 0xf9, 4, 0, 5, 0, 0, 0,
    0x2c, 0, 0, 0, 0, 2, 0, 2, 0, 0,
    2, 2, 0x8c, 0x51, 0,
    0x3b,
  ]);
}

const bunGlobal = (globalThis as { Bun?: { version: string } }).Bun;
const runtime = bunGlobal ? `Bun ${bunGlobal.version}` : `Node ${process.version}`;
console.log(`Running jxrconverter N-API tests on ${runtime}`);
console.log(`Addon: ${getAddonPath()}`);
console.log(`Library: ${getLibraryPath()}`);

assert.equal(abiVersion(), 1);
assert.ok(version().length > 0);

const bmp = makeTestBmp(16, 16);

// 1. Inspect
const info = await inspect(bmp);
assert.equal(info.width, 16);
assert.equal(info.height, 16);

// 2. Preview
const prev = await preview(bmp, { maxEdge: 8 });
assert.equal(prev.width, 8);
assert.equal(prev.height, 8);
assert.equal(prev.rgba.length, 8 * 8 * 4);
assert.equal(prev.source.width, 16);

// 3. Convert to PNG, JPEG, WebP, JXL, AVIF concurrently
const targets: Target[] = ['png', 'jpeg', 'webp', 'jxl', 'avif'];
const results = await Promise.all(
  targets.map((target) => convert(bmp, { mode: 'process', target, preset: 'high' }))
);
for (let i = 0; i < targets.length; i++) {
  const res = results[i]!;
  assert.equal(res.width, 16);
  assert.equal(res.height, 16);
  assert.ok(res.data.length > 0, `empty output for ${targets[i]}`);
  const outInfo = await inspect(res.data);
  assert.equal(outInfo.width, 16);
  assert.equal(outInfo.height, 16);
}
assert.equal(results[0]!.data.subarray(0, 4).toString('hex'), '89504e47'); // PNG
assert.equal(results[1]!.data.subarray(0, 2).toString('hex'), 'ffd8'); // JPEG
assert.equal(results[2]!.data.subarray(0, 4).toString('ascii'), 'RIFF'); // WebP

// 4. ConversionSession reuse + animation
const session = await ConversionSession.create(bmp);
try {
  const s1 = await session.convert({ mode: 'process', target: 'png' });
  const s2 = await session.convert({ mode: 'process', target: 'webp' });
  assert.ok(s1.data.length > 0 && s2.data.length > 0);
} finally {
  session.close();
}

const gif = makeTestGif();
const animSession = await ConversionSession.create(gif);
try {
  const animWebp = await animSession.convertAnimation({ target: 'webp' });
  assert.equal(animWebp.data.subarray(0, 4).toString('ascii'), 'RIFF');
  assert.equal(animWebp.encoding, 'Animated WebP');
} finally {
  animSession.close();
}

// 5. Invalid option rejection
await assert.rejects(
  () => convert(bmp, { unknownOption: true } as unknown as ConvertOptions),
  /Unknown option/
);

// 6. AbortSignal cancellation
const ac = new AbortController();
ac.abort();
await assert.rejects(
  () => convert(bmp, { mode: 'process', target: 'png' }, { signal: ac.signal }),
  /cancelled/i
);

console.log(`All jxrconverter N-API tests passed on ${runtime}!`);
