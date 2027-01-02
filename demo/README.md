<h1 align="center">
<img src="../assets/icons/jxrconverter.svg" width="200" alt="JXRConverter">
<img src="../assets/icons/hayase_yuuka.avif" width="200" alt="hayase_yuuka">
<br>JXRConverter &#124; Web Demo<br>
</h1>

<p align="center">
  <a href="https://yuuka.aly.ac/">
    <img src="https://img.shields.io/badge/Web%20Demo-yuuka.aly.ac-blue?style=flat" alt="Web Demo">
  </a>
  <a href="https://github.com/craftingmod/JXRConverter/actions/workflows/demo-pages.yml">
    <img src="https://github.com/craftingmod/JXRConverter/actions/workflows/demo-pages.yml/badge.svg" alt="Deploy demo">
  </a>
  <a href="https://github.com/craftingmod/JXRConverter/releases">
    <img src="https://img.shields.io/github/v/release/craftingmod/JXRConverter" alt="Latest Release">
  </a>
</p>

> *Blue Archive* and the character Hayase Yuuka are © NEXON Games Co., Ltd. / NEXON Korea Corp. / Yostar, Inc. This logo is used for non-commercial fan purposes only (not covered by the project's MIT/GPLv3 license) and has no official affiliation.

**Browser-based HDR image converter demo powered by [JXRConverter](../README.md) WebAssembly (`wasm32`).**

Built with `preact` and bundled with `bun build`, running the `wasm32` conversion engine in a Web Worker with `SharedArrayBuffer` and pthreads.

## Live Demo

Try it directly at **[yuuka.aly.ac](https://yuuka.aly.ac/)**.

The app requires cross-origin isolation (`Cross-Origin-Opener-Policy: same-origin` and `Cross-Origin-Embedder-Policy: credentialless`) for `SharedArrayBuffer` / WebAssembly threads.

## Local Development

```bash
cd demo
bun install
bun run dev
```

`server.ts` serves the app at `http://localhost:3000` with COOP/COEP headers enabled and looks up the `wasm32` runtime assets (`index.mjs`, `jxrc.mjs`, `jxrc.wasm`, `jxrc_raw.mjs`, `jxrc_raw.wasm`, `worker.mjs`) in this order:

1. `JXRC_WASM_DIR` environment variable
2. `../build-wasm32/bindings/wasm`
3. `../bindings/yuuka/wasm/dist/wasm32`

## Build & Type Check

```bash
bun run typecheck
bun run build
```

`bun run build` outputs:

- Static frontend bundle in `dist/`
- WebAssembly runtime files in `dist/jxrc/` (including `jxrc_raw.*` for camera RAW decoding)
- Cloudflare response headers in `dist/_headers` (copied from [public/_headers](public/_headers))

## Deployment

The demo is deployed to **Cloudflare Workers (Static Assets)** (`yuuka-image`) via GitHub Actions:

- Config: [wrangler.json](wrangler.json) (`assets.directory: "./dist"`)
- Workflow: [demo-pages.yml](../.github/workflows/demo-pages.yml)
  - Triggers on `push` to `v*` tags (matching [release.yml](../.github/workflows/release.yml)) and manual `workflow_dispatch`
  - Reuses [yuuka-wasm.yml](../.github/workflows/yuuka-wasm.yml) to build the `wasm32-runtime` artifact
  - Passes `JXRC_WASM_DIR` to `bun run build`, verifies `jxrc.wasm` and `jxrc_raw.wasm`, and deploys `demo/dist` with `cloudflare/wrangler-action@v3`
- Required repository secrets: `CLOUDFLARE_API_TOKEN` (`Account → Workers Scripts → Edit`) and `CLOUDFLARE_ACCOUNT_ID`

## Related Links

- [JXRConverter README](../README.md)
- [WebAssembly build documentation](../docs/wasm.md)
- [Conversion matrix](../docs/conversion-matrix.md)
- [Yuuka bindings README](../bindings/yuuka/README.md)
