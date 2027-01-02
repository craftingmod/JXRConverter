# JXRConverter Web Demo (`preact` + `bun build`)

브라우저에서 `wasm32` 빌드의 `JXRConverter` 엔진을 실행하는 최소 웹 데모입니다.

## 설치 및 실행

```bash
cd demo
bun install
bun run dev
```

`server.ts`가 COOP/COEP 헤더(`credentialless`)를 적용한 상태로 `http://localhost:3000`에서 실행되며, 아래 순서로 `wasm32` 에셋(`index.mjs`, `jxrc.mjs`, `jxrc.wasm`, `worker.mjs`)을 자동으로 찾습니다.

1. `JXRC_WASM_DIR` 환경 변수
2. `../build-wasm32/bindings/wasm`
3. `../bindings/yuuka/wasm/dist/wasm32`

## 프로덕션 빌드

```bash
bun run build
```

`dist/` 폴더에 번들링된 정적 파일, `dist/jxrc/` 아래의 `wasm32` 에셋, 그리고 Cloudflare Pages용 `dist/_headers`가 함께 복사됩니다.

## 타입 체크

```bash
bun run typecheck
```

## Cloudflare Pages 배포

- Build output directory: `dist`
- `dist/_headers`에 `Cross-Origin-Opener-Policy: same-origin`과 `Cross-Origin-Embedder-Policy: credentialless`, WASM MIME/캐싱 헤더가 이미 포함돼 있습니다.
- Emscripten 빌드는 GitHub Actions에서 `wasm32`를 먼저 빌드한 뒤 `JXRC_WASM_DIR`로 경로를 넘겨 `bun run build`를 실행하면 가장 깔끔합니다.
