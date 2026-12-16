# yuuka

`sharp`-style fluent HDR image converter for **Node.js** and **Bun**, powered by `JXRConverter` (`libjxrc` C ABI + thin Node-API wrapper).

## Quick Start

```js
import yuuka from 'yuuka';

// 1. Buffer-to-Buffer conversion
const { data, info } = await yuuka(inputBuffer)
  .resize(2048)
  .toneMap({ mapper: 'skiv-custom', shoulder: 0.5 })
  .avif({ preset: 'high', hdr: 'gainmap', speed: 6 })
  .toBuffer({ resolveWithObject: true });

// 2. Reuse one decoded ConversionSession across multiple outputs via clone()
const base = yuuka('input.jxr').process();
const [avifGainmap, sdrJpeg, thumb] = await Promise.all([
  base.clone().avif({ hdr: 'gainmap', preset: 'high' }).toBuffer(),
  base.clone().toneMap().jpeg({ quality: 90 }).toBuffer(),
  base.clone().preview({ maxEdge: 384 }),
]);
base.close();

// 3. Direct File-to-File fast path
await yuuka('camera.dng')
  .raw({ hdrMode: 'boost', targetNits: 1500 })
  .avif({ hdr: 'gainmap' })
  .toFile('output.avif');

// 4. Animated conversion
const animWebp = await yuuka(gifBuffer)
  .animated()
  .webp({ preset: 'high' })
  .toBuffer();

// 5. Global concurrency control
yuuka.concurrency(2);
```

## Low-level Core API (`yuuka/core`)

For direct 1:1 `libjxrc` C ABI access (`inspect`, `preview`, `convert`, `ConversionSession`), import from `yuuka/core`:

```js
import { inspect, convert, ConversionSession } from 'yuuka/core';

const info = await inspect(inputBuffer);
const result = await convert(inputBuffer, { mode: 'process', target: 'avif-gainmap', preset: 'high' });
```

## Running Tests

```sh
npm --prefix bindings/yuuka run build
node bindings/yuuka/test.ts
bun bindings/yuuka/test.ts
```
