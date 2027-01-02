import { useEffect, useRef, useState } from "preact/hooks"
import { JxrcWebClient, MIME_BY_TARGET, type EngineInfo } from "./converter"

type PresetId = "avif-gainmap" | "avif-pq" | "jpeg" | "jxl" | "png" | "webp"

interface PresetOption {
  id: PresetId
  label: string
  options: Record<string, unknown>
}

const PRESETS: PresetOption[] = [
  {
    id: "avif-gainmap",
    label: "AVIF Gain Map",
    options: { mode: "process", target: "avif-gainmap", preset: "medium" },
  },
  {
    id: "avif-pq",
    label: "AVIF PQ (HDR)",
    options: { mode: "process", target: "avif-pq", preset: "medium" },
  },
  {
    id: "jpeg",
    label: "JPEG (SDR 톤매핑)",
    options: { mode: "process", target: "jpeg", sdrToneMap: true },
  },
  {
    id: "jxl",
    label: "JXL",
    options: { mode: "process", target: "jxl", preset: "medium" },
  },
  {
    id: "png",
    label: "PNG",
    options: { mode: "process", target: "png", sdrToneMap: true },
  },
  {
    id: "webp",
    label: "WebP",
    options: { mode: "process", target: "webp", sdrToneMap: true },
  },
]

const MAX_BROWSER_MEGAPIXELS = 50

function formatBytes(bytes: number): string {
  if (bytes < 1024) return `${bytes} B`
  if (bytes < 1024 * 1024) return `${(bytes / 1024).toFixed(1)} KiB`
  return `${(bytes / (1024 * 1024)).toFixed(2)} MiB`
}

function getMegapixels(info: Record<string, unknown> | null): number | null {
  if (!info) return null
  const w = typeof info.width === "number" ? info.width : null
  const h = typeof info.height === "number" ? info.height : null
  if (!w || !h) return null
  return (w * h) / 1_000_000
}

export function App() {
  const clientRef = useRef<JxrcWebClient | null>(null)
  const previewCanvasRef = useRef<HTMLCanvasElement | null>(null)

  const [engineInfo, setEngineInfo] = useState<EngineInfo | null>(null)
  const [status, setStatus] = useState<string>("파일을 선택하거나 드롭하면 WASM 엔진을 초기화합니다.")
  const [busy, setBusy] = useState(false)
  const [error, setError] = useState<string | null>(null)

  const [fileName, setFileName] = useState<string | null>(null)
  const [inputBytes, setInputBytes] = useState<Uint8Array | null>(null)
  const [inspectInfo, setInspectInfo] = useState<Record<string, unknown> | null>(null)

  const [preset, setPreset] = useState<PresetId>("avif-gainmap")
  const [maxEdge, setMaxEdge] = useState<number>(2048)

  const [outputUrl, setOutputUrl] = useState<string | null>(null)
  const [outputSize, setOutputSize] = useState<number | null>(null)
  const [outputExt, setOutputExt] = useState<string>("avif")
  const [outputInfo, setOutputInfo] = useState<Record<string, unknown> | null>(null)
  const [elapsedMs, setElapsedMs] = useState<number | null>(null)

  const isolated = typeof self !== "undefined" && Boolean(self.crossOriginIsolated)

  useEffect(() => {
    clientRef.current = new JxrcWebClient("/jxrc")
    return () => {
      clientRef.current?.dispose()
      clientRef.current = null
    }
  }, [])

  useEffect(() => {
    return () => {
      if (outputUrl) URL.revokeObjectURL(outputUrl)
    }
  }, [outputUrl])

  async function ensureEngine(): Promise<JxrcWebClient> {
    const client = clientRef.current
    if (!client) throw new Error("클라이언트가 준비되지 않았습니다.")
    if (!engineInfo) {
      setStatus("WASM 엔진 초기화 중…")
      const info = await client.ready()
      setEngineInfo(info)
    }
    return client
  }

  function renderRgbaPreview(data: Uint8Array, width: number, height: number) {
    const canvas = previewCanvasRef.current
    if (!canvas) return
    canvas.width = width
    canvas.height = height
    const ctx = canvas.getContext("2d")
    if (!ctx) return
    const clamped = new Uint8ClampedArray(data.buffer.slice(data.byteOffset, data.byteOffset + data.byteLength))
    ctx.putImageData(new ImageData(clamped, width, height), 0, 0)
  }

  async function handleFile(file: File) {
    setError(null)
    setOutputUrl(null)
    setOutputSize(null)
    setOutputInfo(null)
    setElapsedMs(null)
    setBusy(true)

    try {
      const client = await ensureEngine()
      const bytes = new Uint8Array(await file.arrayBuffer())
      setFileName(file.name)
      setInputBytes(bytes)

      setStatus("메타데이터 분석 중…")
      const info = await client.inspect(bytes)
      setInspectInfo(info)

      const mp = getMegapixels(info)
      if (mp !== null && mp > MAX_BROWSER_MEGAPIXELS) {
        setStatus(
          `원본이 ${mp.toFixed(1)} MP로 큽니다. 브라우저 메모리 보호를 위해 maxEdge 리사이즈를 권장합니다.`,
        )
      } else {
        setStatus("미리보기 생성 중…")
        const preview = await client.preview(bytes, 512)
        const pw = typeof preview.info.width === "number" ? preview.info.width : 0
        const ph = typeof preview.info.height === "number" ? preview.info.height : 0
        if (pw > 0 && ph > 0) {
          renderRgbaPreview(preview.data, pw, ph)
        }
        setStatus("변환할 옵션을 선택하고 실행하세요.")
      }
    } catch (err) {
      setError(err instanceof Error ? err.message : String(err))
      setStatus("오류가 발생했습니다.")
    } finally {
      setBusy(false)
    }
  }

  async function handleConvert() {
    if (!inputBytes) return
    setError(null)
    setBusy(true)

    const selected = PRESETS.find((p) => p.id === preset) ?? PRESETS[0]!
    const targetMeta = MIME_BY_TARGET[selected.id] ?? { mime: "application/octet-stream", ext: "bin" }

    try {
      const client = await ensureEngine()
      setStatus(`${selected.label} 변환 중…`)
      const started = performance.now()
      const result = await client.convert(inputBytes, {
        ...selected.options,
        ...(maxEdge > 0 ? { maxEdge } : {}),
      })
      const ms = Math.round(performance.now() - started)

      const copy = new Uint8Array(result.data)
      const blob = new Blob([copy], { type: targetMeta.mime })
      setOutputUrl(URL.createObjectURL(blob))
      setOutputSize(result.data.byteLength)
      setOutputExt(targetMeta.ext)
      setOutputInfo(result.info)
      setElapsedMs(ms)
      setStatus(`변환 완료 (${ms} ms)`)
    } catch (err) {
      setError(err instanceof Error ? err.message : String(err))
      setStatus("변환에 실패했습니다.")
    } finally {
      setBusy(false)
    }
  }

  const downloadName = fileName
    ? `${fileName.replace(/\.[^.]+$/, "")}.${outputExt}`
    : `output.${outputExt}`
  const mp = getMegapixels(inspectInfo)

  return (
    <main class="container">
      <header class="header">
        <div>
          <h1>JXRConverter Web Demo</h1>
          <p class="subtitle">브라우저에서 바로 실행되는 wasm32 HDR 이미지 변환 데모</p>
        </div>
        <span class={`badge ${isolated ? "ok" : "warn"}`}>
          {isolated ? "COI 활성화됨" : "COI 비활성화"}
        </span>
      </header>

      {!isolated && (
        <section class="alert">
          현재 페이지에 <code>Cross-Origin-Opener-Policy</code> / <code>Cross-Origin-Embedder-Policy</code>{" "}
          헤더가 적용되지 않았습니다. <code>bun run dev</code> 또는 Cloudflare Pages(<code>_headers</code>)로
          서빙해 주세요.
        </section>
      )}

      <section
        class="dropzone"
        onDragOver={(e) => e.preventDefault()}
        onDrop={(e) => {
          e.preventDefault()
          const file = e.dataTransfer?.files[0]
          if (file && !busy) void handleFile(file)
        }}
      >
        <input
          id="file-input"
          type="file"
          disabled={busy}
          onChange={(e) => {
            const file = (e.currentTarget as HTMLInputElement).files?.[0]
            if (file) void handleFile(file)
          }}
        />
        <label for="file-input" class="dropzone-label">
          <strong>{fileName ?? "이미지 파일을 선택하거나 여기에 드롭"}</strong>
          <span>JXR, AVIF, JXL, HEIF, PNG, JPEG, WebP, EXR, HDR 지원 · 모든 처리는 로컬 브라우저에서 수행</span>
        </label>
      </section>

      <section class="controls">
        <div class="field">
          <label for="preset">출력 포맷</label>
          <select
            id="preset"
            value={preset}
            disabled={busy}
            onChange={(e) => setPreset((e.currentTarget as HTMLSelectElement).value as PresetId)}
          >
            {PRESETS.map((p) => (
              <option key={p.id} value={p.id}>
                {p.label}
              </option>
            ))}
          </select>
        </div>

        <div class="field">
          <label for="max-edge">최대 변 길이 (maxEdge, 0 = 원본)</label>
          <input
            id="max-edge"
            type="number"
            min={0}
            step={256}
            value={maxEdge}
            disabled={busy}
            onInput={(e) => setMaxEdge(Number((e.currentTarget as HTMLInputElement).value) || 0)}
          />
        </div>

        <button class="primary" disabled={busy || !inputBytes} onClick={() => void handleConvert()}>
          {busy ? "처리 중…" : "변환 실행"}
        </button>
      </section>

      <p class="status">
        {status}
        {engineInfo ? ` · engine ${engineInfo.version}` : ""}
      </p>

      {error && <section class="alert error">{error}</section>}

      <section class="grid">
        <article class="card">
          <h2>원본 미리보기</h2>
          <canvas ref={previewCanvasRef} class="preview-canvas" />
          {inputBytes && (
            <dl class="meta">
              <dt>파일 크기</dt>
              <dd>{formatBytes(inputBytes.byteLength)}</dd>
              {mp !== null && (
                <>
                  <dt>해상도</dt>
                  <dd>
                    {String(inspectInfo?.width)} × {String(inspectInfo?.height)} ({mp.toFixed(1)} MP)
                  </dd>
                </>
              )}
            </dl>
          )}
          {inspectInfo && <pre class="json">{JSON.stringify(inspectInfo, null, 2)}</pre>}
        </article>

        <article class="card">
          <h2>변환 결과</h2>
          {outputUrl ? (
            <>
              <img src={outputUrl} alt="변환 결과 미리보기" class="preview-image" />
              <div class="result-bar">
                <span>
                  {outputSize !== null ? formatBytes(outputSize) : ""}
                  {elapsedMs !== null ? ` · ${elapsedMs} ms` : ""}
                </span>
                <a class="download" href={outputUrl} download={downloadName}>
                  다운로드 ({outputExt.toUpperCase()})
                </a>
              </div>
              {outputInfo && <pre class="json">{JSON.stringify(outputInfo, null, 2)}</pre>}
            </>
          ) : (
            <p class="placeholder">아직 변환 결과가 없습니다.</p>
          )}
        </article>
      </section>

      <footer class="footer">
        초대형 원본(예: 200MP HDR 풀해상도)은 브라우저 <code>wasm32</code> 메모리 상한(4 GiB)을 초과할 수
        있으므로 네이티브 CLI(<code>jxrconvert</code>) 또는 <code>yuuka-image</code>를 사용해 주세요.
      </footer>
    </main>
  )
}
