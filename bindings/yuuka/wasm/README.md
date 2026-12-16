# @yuuka-image/wasm

Standalone Memory64 WebAssembly build of [JXRConverter](../../../README.md), with browser Module Worker client and Vite / `Bun.serve` hosting helpers.

It also serves as the optional WebAssembly fallback for [`yuuka-image`](../README.md) on Node.js.

## Installation

```bash
npm install @yuuka-image/wasm
```

No native platform binaries are downloaded.

## Browser Usage (`@yuuka-image/wasm/web`)

```typescript
import { createYuuka } from "@yuuka-image/wasm/web"

const yuuka = createYuuka({ baseUrl: "/jxrc" })

const output = await yuuka(inputBytes)
  .process()
  .resize(2048)
  .avif({ preset: "medium", hdr: "gainmap" })
  .toBuffer()
```

For low-level Worker RPC (`inspect`, `preview`, `convert`, `createSession`), `createWebConverter` is also exported from `@yuuka-image/wasm/web`.

### React Example

```tsx
import { useEffect, useRef, useState } from "react"
import { createYuuka, type YuukaWebFn } from "@yuuka-image/wasm/web"

export function ImageConverter() {
  const yuukaRef = useRef<YuukaWebFn | null>(null)
  const [previewUrl, setPreviewUrl] = useState<string | null>(null)
  const [busy, setBusy] = useState(false)

  useEffect(() => {
    const yuuka = createYuuka({ baseUrl: "/jxrc" })
    yuukaRef.current = yuuka
    return () => {
      yuuka.dispose()
      yuukaRef.current = null
    }
  }, [])

  useEffect(() => {
    return () => {
      if (previewUrl) URL.revokeObjectURL(previewUrl)
    }
  }, [previewUrl])

  async function handleFileChange(e: React.ChangeEvent<HTMLInputElement>) {
    const file = e.target.files?.[0]
    const yuuka = yuukaRef.current
    if (!file || !yuuka) return

    setBusy(true)
    try {
      const input = new Uint8Array(await file.arrayBuffer())
      const output = await yuuka(input)
        .process()
        .resize(2048)
        .avif({ preset: "medium", hdr: "gainmap" })
        .toBuffer()

      const blob = new Blob([output], { type: "image/avif" })
      setPreviewUrl(URL.createObjectURL(blob))
    } finally {
      setBusy(false)
    }
  }

  return (
    <div>
      <input type="file" onChange={handleFileChange} disabled={busy} />
      {previewUrl && <img src={previewUrl} alt="Converted preview" />}
    </div>
  )
}
```

### Serving with Vite (`@yuuka-image/wasm/vite`)

```typescript
import { defineConfig } from "vite"
import { jxrcPlugin } from "@yuuka-image/wasm/vite"

export default defineConfig({
  plugins: [jxrcPlugin({ basePath: "/jxrc", coep: "credentialless" })],
})
```

### Serving with Bun (`@yuuka-image/wasm/bun`)

```typescript
import { createJxrcHandler } from "@yuuka-image/wasm/bun"

const jxrc = createJxrcHandler({ basePath: "/jxrc", coep: "credentialless" })

Bun.serve({
  port: 3000,
  fetch: jxrc.wrapFetch(() => new Response(Bun.file("./dist/index.html"))),
})
```

> `coep` defaults to `"credentialless"` and can be set to `"require-corp"`. Browser execution requires Memory64, SIMD128, Wasm exception handling, and `SharedArrayBuffer` (cross-origin isolation). See [docs/wasm.md](../../../docs/wasm.md) for details.

## Direct Low-level Usage (`@yuuka-image/wasm`)

```typescript
import { createConverter } from "@yuuka-image/wasm"

const converter = await createConverter()
try {
  const { data, info } = converter.convert(inputBytes, {
    mode: "process",
    target: "avif-pq",
  })
} finally {
  converter.close()
}
```
