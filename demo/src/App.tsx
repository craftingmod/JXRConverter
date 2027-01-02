import { useEffect, useRef, useState } from "preact/hooks"
import { JxrcWebClient, MIME_BY_TARGET, type EngineInfo } from "./converter"
import { buildZip } from "./zip"

type TargetId =
  | "avif-gainmap"
  | "avif"
  | "avif-pq"
  | "avif-hlg"
  | "jxl"
  | "jxl-gainmap"
  | "jxl-pq"
  | "jxl-hlg"
  | "jxl-linear"
  | "jxl-scrgb"
  | "jpeg"
  | "jpeg-gainmap"
  | "png"
  | "png-pq"
  | "png-hlg"
  | "webp"

interface FormatVariant {
  id: TargetId
  label: string
  hint?: string
  fileTag: string
  options: Record<string, unknown>
}

interface FormatGroup {
  id: string
  name: string
  primary: FormatVariant
  extras: FormatVariant[]
}

const FORMAT_GROUPS: FormatGroup[] = [
  {
    id: "avif",
    name: "AVIF",
    primary: {
      id: "avif-gainmap",
      label: "Gain Map",
      hint: "HDR 호환",
      fileTag: "gainmap",
      options: { mode: "process", target: "avif-gainmap", preset: "medium" },
    },
    extras: [
      {
        id: "avif",
        label: "SDR / source",
        fileTag: "sdr",
        options: { mode: "process", target: "avif", preset: "medium" },
      },
      {
        id: "avif-pq",
        label: "PQ (HDR)",
        fileTag: "pq",
        options: { mode: "process", target: "avif-pq", preset: "medium" },
      },
      {
        id: "avif-hlg",
        label: "HLG (HDR)",
        fileTag: "hlg",
        options: { mode: "process", target: "avif-hlg", preset: "medium" },
      },
    ],
  },
  {
    id: "jxl",
    name: "JXL",
    primary: {
      id: "jxl",
      label: "SDR",
      fileTag: "sdr",
      options: { mode: "process", target: "jxl", preset: "medium" },
    },
    extras: [
      {
        id: "jxl-gainmap",
        label: "Gain Map",
        fileTag: "gainmap",
        options: { mode: "process", target: "jxl-gainmap", preset: "medium" },
      },
      {
        id: "jxl-pq",
        label: "PQ (HDR)",
        fileTag: "pq",
        options: { mode: "process", target: "jxl-pq", preset: "medium" },
      },
      {
        id: "jxl-hlg",
        label: "HLG (HDR)",
        fileTag: "hlg",
        options: { mode: "process", target: "jxl-hlg", preset: "medium" },
      },
      {
        id: "jxl-linear",
        label: "Linear HDR",
        fileTag: "linear",
        options: { mode: "process", target: "jxl-linear", preset: "medium" },
      },
      {
        id: "jxl-scrgb",
        label: "scRGB HDR",
        fileTag: "scrgb",
        options: { mode: "process", target: "jxl-scrgb", preset: "medium" },
      },
    ],
  },
  {
    id: "jpeg",
    name: "JPEG",
    primary: {
      id: "jpeg",
      label: "SDR",
      hint: "톤매핑",
      fileTag: "sdr",
      options: { mode: "process", target: "jpeg", sdrToneMap: true },
    },
    extras: [
      {
        id: "jpeg-gainmap",
        label: "Gain Map",
        fileTag: "gainmap",
        options: { mode: "process", target: "jpeg-gainmap", preset: "medium" },
      },
    ],
  },
  {
    id: "png",
    name: "PNG",
    primary: {
      id: "png",
      label: "SDR / source",
      fileTag: "sdr",
      options: { mode: "process", target: "png", sdrToneMap: true },
    },
    extras: [
      {
        id: "png-pq",
        label: "PQ (HDR)",
        fileTag: "pq",
        options: { mode: "process", target: "png-pq", preset: "medium" },
      },
      {
        id: "png-hlg",
        label: "HLG (HDR)",
        fileTag: "hlg",
        options: { mode: "process", target: "png-hlg", preset: "medium" },
      },
    ],
  },
  {
    id: "webp",
    name: "WebP",
    primary: {
      id: "webp",
      label: "SDR",
      fileTag: "sdr",
      options: { mode: "process", target: "webp", sdrToneMap: true },
    },
    extras: [],
  },
]

const ALL_VARIANTS = new Map<TargetId, { group: FormatGroup; variant: FormatVariant }>()
for (const group of FORMAT_GROUPS) {
  ALL_VARIANTS.set(group.primary.id, { group, variant: group.primary })
  for (const extra of group.extras) {
    ALL_VARIANTS.set(extra.id, { group, variant: extra })
  }
}

const MAX_BROWSER_MEGAPIXELS = 50

type ItemStatus = "loading" | "ready" | "converting" | "done" | "error"

interface ConvertedOutput {
  targetId: TargetId
  label: string
  fileName: string
  mime: string
  data: Uint8Array
  url: string
  size: number
  elapsedMs: number
}

interface ImageItem {
  id: string
  name: string
  bytes: Uint8Array
  size: number
  width: number | null
  height: number | null
  isHdr: boolean
  hasGainMap: boolean
  tooLarge: boolean
  previewUrl: string | null
  status: ItemStatus
  statusText: string | null
  error: string | null
  outputs: ConvertedOutput[]
}

function formatBytes(bytes: number): string {
  if (bytes < 1024) return `${bytes} B`
  if (bytes < 1024 * 1024) return `${(bytes / 1024).toFixed(1)} KB`
  return `${(bytes / (1024 * 1024)).toFixed(1)} MB`
}

function stripExt(name: string): string {
  const idx = name.lastIndexOf(".")
  return idx > 0 ? name.slice(0, idx) : name
}

function rgbaToBlobUrl(data: Uint8Array, width: number, height: number): Promise<string | null> {
  return new Promise((resolve) => {
    const canvas = document.createElement("canvas")
    canvas.width = width
    canvas.height = height
    const ctx = canvas.getContext("2d")
    if (!ctx) {
      resolve(null)
      return
    }
    const copy = new Uint8ClampedArray(data.byteLength)
    copy.set(data)
    ctx.putImageData(new ImageData(copy, width, height), 0, 0)
    canvas.toBlob(
      (blob) => resolve(blob ? URL.createObjectURL(blob) : null),
      "image/webp",
      0.85,
    )
  })
}

function revokeItemUrls(item: ImageItem) {
  if (item.previewUrl) URL.revokeObjectURL(item.previewUrl)
  for (const out of item.outputs) URL.revokeObjectURL(out.url)
}

function buildOutputFileName(
  sourceName: string,
  targetId: TargetId,
  selectedTargets: TargetId[],
): string {
  const meta = MIME_BY_TARGET[targetId] ?? { mime: "application/octet-stream", ext: "bin" }
  const entry = ALL_VARIANTS.get(targetId)
  const base = stripExt(sourceName)
  const sameExtCount = selectedTargets.filter(
    (id) => (MIME_BY_TARGET[id]?.ext ?? "bin") === meta.ext,
  ).length
  if (sameExtCount > 1 && entry) {
    return `${base}_${entry.variant.fileTag}.${meta.ext}`
  }
  return `${base}.${meta.ext}`
}

function dedupeFileName(name: string, used: Set<string>): string {
  if (!used.has(name)) {
    used.add(name)
    return name
  }
  const dot = name.lastIndexOf(".")
  const stem = dot > 0 ? name.slice(0, dot) : name
  const ext = dot > 0 ? name.slice(dot) : ""
  let i = 2
  while (used.has(`${stem}_${i}${ext}`)) i++
  const unique = `${stem}_${i}${ext}`
  used.add(unique)
  return unique
}

export function App() {
  const clientRef = useRef<JxrcWebClient | null>(null)
  const fileInputRef = useRef<HTMLInputElement | null>(null)
  const itemsRef = useRef<ImageItem[]>([])
  const idSeqRef = useRef(1)
  const dragDepthRef = useRef(0)

  const [engineInfo, setEngineInfo] = useState<EngineInfo | null>(null)
  const [items, setItems] = useState<ImageItem[]>([])
  const [selectedTargets, setSelectedTargets] = useState<TargetId[]>(["avif-gainmap"])
  const [expandedGroups, setExpandedGroups] = useState<string[]>([])
  const [maxEdge, setMaxEdge] = useState<number>(2048)
  const [optionsOpen, setOptionsOpen] = useState(false)
  const [dragging, setDragging] = useState(false)
  const [converting, setConverting] = useState(false)
  const [progress, setProgress] = useState<{ done: number; total: number } | null>(null)
  const [globalError, setGlobalError] = useState<string | null>(null)

  const isolated = typeof self !== "undefined" && Boolean(self.crossOriginIsolated)

  useEffect(() => {
    itemsRef.current = items
  }, [items])

  useEffect(() => {
    clientRef.current = new JxrcWebClient("/jxrc")
    return () => {
      for (const item of itemsRef.current) revokeItemUrls(item)
      clientRef.current?.dispose()
      clientRef.current = null
    }
  }, [])

  function updateItem(id: string, patch: Partial<ImageItem> | ((prev: ImageItem) => Partial<ImageItem>)) {
    setItems((prev) =>
      prev.map((item) => {
        if (item.id !== id) return item
        const next = typeof patch === "function" ? patch(item) : patch
        return { ...item, ...next }
      }),
    )
  }

  async function ensureEngine(): Promise<JxrcWebClient> {
    const client = clientRef.current
    if (!client) throw new Error("클라이언트가 준비되지 않았습니다.")
    if (!engineInfo) {
      const info = await client.ready()
      setEngineInfo(info)
    }
    return client
  }

  async function addFiles(fileList: FileList | File[]) {
    const files = Array.from(fileList)
    if (files.length === 0) return
    setGlobalError(null)

    const placeholders: ImageItem[] = files.map((file) => ({
      id: `img-${idSeqRef.current++}`,
      name: file.name,
      bytes: new Uint8Array(0),
      size: file.size,
      width: null,
      height: null,
      isHdr: false,
      hasGainMap: false,
      tooLarge: false,
      previewUrl: null,
      status: "loading",
      statusText: "분석 중…",
      error: null,
      outputs: [],
    }))

    setItems((prev) => [...prev, ...placeholders])

    let client: JxrcWebClient
    try {
      client = await ensureEngine()
    } catch (err) {
      const message = err instanceof Error ? err.message : String(err)
      setGlobalError(message)
      for (const p of placeholders) {
        updateItem(p.id, { status: "error", statusText: null, error: message })
      }
      return
    }

    for (let i = 0; i < files.length; i++) {
      const file = files[i]!
      const placeholder = placeholders[i]!
      try {
        const bytes = new Uint8Array(await file.arrayBuffer())
        const info = await client.inspect(bytes)
        const w = typeof info.width === "number" ? info.width : null
        const h = typeof info.height === "number" ? info.height : null
        const mp = w && h ? (w * h) / 1_000_000 : null
        const tooLarge = mp !== null && mp > MAX_BROWSER_MEGAPIXELS

        let previewUrl: string | null = null
        if (!tooLarge) {
          const preview = await client.preview(bytes, 384)
          const pw = typeof preview.info.width === "number" ? preview.info.width : 0
          const ph = typeof preview.info.height === "number" ? preview.info.height : 0
          if (pw > 0 && ph > 0) {
            previewUrl = await rgbaToBlobUrl(preview.data, pw, ph)
          }
        }

        updateItem(placeholder.id, {
          bytes,
          width: w,
          height: h,
          isHdr: Boolean(info.hdr),
          hasGainMap: Boolean(info.gainmap),
          tooLarge,
          previewUrl,
          status: "ready",
          statusText: null,
          error: null,
        })
      } catch (err) {
        updateItem(placeholder.id, {
          status: "error",
          statusText: null,
          error: err instanceof Error ? err.message : String(err),
        })
      }
    }
  }

  function removeItem(id: string) {
    setItems((prev) => {
      const target = prev.find((it) => it.id === id)
      if (target) revokeItemUrls(target)
      return prev.filter((it) => it.id !== id)
    })
  }

  function clearAll() {
    for (const item of itemsRef.current) revokeItemUrls(item)
    setItems([])
    setProgress(null)
    setGlobalError(null)
  }

  function toggleTarget(id: TargetId) {
    setSelectedTargets((prev) =>
      prev.includes(id) ? prev.filter((t) => t !== id) : [...prev, id],
    )
  }

  function toggleGroupExpand(groupId: string) {
    setExpandedGroups((prev) =>
      prev.includes(groupId) ? prev.filter((g) => g !== groupId) : [...prev, groupId],
    )
  }

  function openFilePicker() {
    fileInputRef.current?.click()
  }

  async function handleConvertAll() {
    const targets = selectedTargets
    const queue = itemsRef.current.filter((it) => it.bytes.byteLength > 0 && it.status !== "loading")
    if (queue.length === 0 || targets.length === 0 || converting) return

    setGlobalError(null)
    setConverting(true)
    const totalJobs = queue.length * targets.length
    let doneJobs = 0
    setProgress({ done: 0, total: totalJobs })

    let client: JxrcWebClient
    try {
      client = await ensureEngine()
    } catch (err) {
      setGlobalError(err instanceof Error ? err.message : String(err))
      setConverting(false)
      setProgress(null)
      return
    }

    for (const item of queue) {
      for (const old of item.outputs) URL.revokeObjectURL(old.url)
      updateItem(item.id, {
        status: "converting",
        statusText: `변환 중 (0/${targets.length})`,
        error: null,
        outputs: [],
      })

      let session = null as Awaited<ReturnType<JxrcWebClient["createSession"]>> | null
      const nextOutputs: ConvertedOutput[] = []
      const failures: string[] = []

      try {
        session = await client.createSession(item.bytes)
        for (let idx = 0; idx < targets.length; idx++) {
          const targetId = targets[idx]!
          const entry = ALL_VARIANTS.get(targetId)
          if (!entry) continue
          const meta = MIME_BY_TARGET[targetId] ?? { mime: "application/octet-stream", ext: "bin" }
          updateItem(item.id, {
            statusText: `${entry.group.name} 변환 중 (${idx + 1}/${targets.length})`,
          })
          try {
            const started = performance.now()
            const result = await session.convert({
              ...entry.variant.options,
              ...(maxEdge > 0 ? { maxEdge } : {}),
            })
            const elapsedMs = Math.round(performance.now() - started)
            const data = new Uint8Array(result.data)
            const blob = new Blob([data], { type: meta.mime })
            nextOutputs.push({
              targetId,
              label: `${entry.group.name}${targets.length > 1 ? ` · ${entry.variant.label}` : ""}`,
              fileName: buildOutputFileName(item.name, targetId, targets),
              mime: meta.mime,
              data,
              url: URL.createObjectURL(blob),
              size: data.byteLength,
              elapsedMs,
            })
          } catch (err) {
            failures.push(
              `${entry.group.name}: ${err instanceof Error ? err.message : String(err)}`,
            )
          }
          doneJobs++
          setProgress({ done: doneJobs, total: totalJobs })
        }
      } catch (err) {
        failures.push(err instanceof Error ? err.message : String(err))
        doneJobs += targets.length - nextOutputs.length
        setProgress({ done: Math.min(doneJobs, totalJobs), total: totalJobs })
      } finally {
        await session?.close().catch(() => {})
      }

      if (nextOutputs.length > 0 && failures.length === 0) {
        updateItem(item.id, {
          status: "done",
          statusText: null,
          outputs: nextOutputs,
          error: null,
        })
      } else if (nextOutputs.length > 0) {
        updateItem(item.id, {
          status: "done",
          statusText: null,
          outputs: nextOutputs,
          error: `일부 실패: ${failures.join(" / ")}`,
        })
      } else {
        updateItem(item.id, {
          status: "error",
          statusText: null,
          outputs: [],
          error: failures.join(" / ") || "변환에 실패했습니다.",
        })
      }
    }

    setConverting(false)
  }

  function handleDownloadZip() {
    const usedNames = new Set<string>()
    const entries = itemsRef.current.flatMap((item) =>
      item.outputs.map((out) => ({
        name: dedupeFileName(out.fileName, usedNames),
        data: out.data,
      })),
    )
    if (entries.length === 0) return

    if (entries.length === 1) {
      const only = itemsRef.current.flatMap((i) => i.outputs)[0]
      if (!only) return
      const a = document.createElement("a")
      a.href = only.url
      a.download = only.fileName
      a.click()
      return
    }

    const zipBlob = buildZip(entries)
    const zipUrl = URL.createObjectURL(zipBlob)
    const a = document.createElement("a")
    a.href = zipUrl
    a.download = "converted-images.zip"
    a.click()
    window.setTimeout(() => URL.revokeObjectURL(zipUrl), 10_000)
  }

  const readyCount = items.filter((it) => it.bytes.byteLength > 0 && it.status !== "loading").length
  const totalPlannedOutputs = readyCount * selectedTargets.length
  const completedOutputs = items.reduce((sum, it) => sum + it.outputs.length, 0)
  const hasLargeImage = items.some((it) => it.tooLarge)

  return (
    <div
      class={`app-shell ${dragging ? "is-dragging" : ""}`}
      onDragEnter={(e) => {
        e.preventDefault()
        dragDepthRef.current++
        setDragging(true)
      }}
      onDragOver={(e) => {
        e.preventDefault()
      }}
      onDragLeave={(e) => {
        e.preventDefault()
        dragDepthRef.current = Math.max(0, dragDepthRef.current - 1)
        if (dragDepthRef.current === 0) setDragging(false)
      }}
      onDrop={(e) => {
        e.preventDefault()
        dragDepthRef.current = 0
        setDragging(false)
        if (e.dataTransfer?.files?.length && !converting) {
          void addFiles(e.dataTransfer.files)
        }
      }}
    >
      <input
        ref={fileInputRef}
        class="sr-only"
        type="file"
        multiple
        disabled={converting}
        onChange={(e) => {
          const input = e.currentTarget as HTMLInputElement
          if (input.files?.length) void addFiles(input.files)
          input.value = ""
        }}
      />

      <header class="topbar">
        <div class="brand">
          <span class="brand-mark" aria-hidden="true">
            <svg width="18" height="18" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.8" stroke-linecap="round" stroke-linejoin="round">
              <rect x="3" y="3" width="18" height="18" rx="4" />
              <circle cx="8.5" cy="8.5" r="1.75" />
              <path d="M21 15l-4.5-4.5L6 21" />
            </svg>
          </span>
          <h1>JXRConverter</h1>
          <span class="subtitle">
            브라우저 로컬 HDR 이미지 변환
            {engineInfo ? ` · v${engineInfo.version}` : ""}
          </span>
        </div>

        <div class="topbar-actions">
          {items.length > 0 && (
            <button class="btn ghost" disabled={converting} onClick={clearAll}>
              목록 비우기
            </button>
          )}
          <button class="btn secondary" disabled={converting} onClick={openFilePicker}>
            + 이미지 추가
          </button>
        </div>
      </header>

      {!isolated && (
        <div class="banner warn">
          Cross-Origin Isolation 헤더(COOP/COEP)가 비활성화되어 변환 엔진이 동작하지 않을 수 있습니다.{" "}
          <code>bun run dev</code> 또는 <code>_headers</code>가 적용된 환경에서 열어 주세요.
        </div>
      )}

      {globalError && <div class="banner error">{globalError}</div>}

      <div class="workspace">
        <main class="canvas-pane">
          {items.length === 0 ? (
            <button
              type="button"
              class="empty-dropzone"
              disabled={converting}
              onClick={openFilePicker}
            >
              <span class="drop-icon" aria-hidden="true">
                +
              </span>
              <strong>이미지를 여기에 끌어다 놓거나 클릭해서 추가</strong>
              <span class="drop-hint">JXR · AVIF · JXL · HEIF · PNG · JPEG · WebP · EXR · HDR · RAW</span>
            </button>
          ) : (
            <div class="image-grid">
              {items.map((item) => {
                const dimText =
                  item.width && item.height ? `${item.width} × ${item.height}` : null
                return (
                  <article key={item.id} class={`card status-${item.status}`}>
                    <div class="thumb-wrap">
                      {item.previewUrl ? (
                        <img class="thumb" src={item.previewUrl} alt={item.name} />
                      ) : (
                        <div class="thumb-placeholder">
                          {item.status === "loading"
                            ? "불러오는 중…"
                            : item.tooLarge
                              ? "고해상도 (미리보기 생략)"
                              : "미리보기 없음"}
                        </div>
                      )}

                      {(item.hasGainMap || item.isHdr) && (
                        <span class="tag hdr">
                          {item.hasGainMap ? "Gain Map" : "HDR"}
                        </span>
                      )}

                      <button
                        type="button"
                        class="remove-btn"
                        aria-label={`${item.name} 제거`}
                        disabled={converting && item.status === "converting"}
                        onClick={() => removeItem(item.id)}
                      >
                        ×
                      </button>
                    </div>

                    <div class="card-body">
                      <div class="file-name" title={item.name}>
                        {item.name}
                      </div>
                      <div class="file-meta">
                        {dimText ? `${dimText} · ` : ""}
                        {formatBytes(item.size)}
                      </div>

                      {item.status === "loading" && (
                        <div class="card-status muted">{item.statusText ?? "분석 중…"}</div>
                      )}
                      {item.status === "converting" && (
                        <div class="card-status accent">{item.statusText ?? "변환 중…"}</div>
                      )}
                      {item.error && (
                        <div class="card-status error" title={item.error}>
                          {item.error}
                        </div>
                      )}

                      {item.outputs.length > 0 && (
                        <div class="output-chips">
                          {item.outputs.map((out) => (
                            <a
                              key={out.targetId}
                              class="output-chip"
                              href={out.url}
                              download={out.fileName}
                              title={`${out.fileName} (${formatBytes(out.size)}, ${out.elapsedMs}ms)`}
                            >
                              <span>{out.label}</span>
                              <span class="chip-size">{formatBytes(out.size)}</span>
                            </a>
                          ))}
                        </div>
                      )}
                    </div>
                  </article>
                )
              })}

              <button
                type="button"
                class="add-tile"
                disabled={converting}
                onClick={openFilePicker}
              >
                <span class="add-tile-plus">+</span>
                <span>이미지 추가</span>
              </button>
            </div>
          )}

          {dragging && (
            <div class="drag-overlay">
              <span>여기에 놓아 이미지를 추가하세요</span>
            </div>
          )}
        </main>

        <aside class="panel">
          <div class="panel-header">
            <h2>변환 포맷</h2>
            {selectedTargets.length > 0 && (
              <button
                type="button"
                class="link-btn"
                disabled={converting}
                onClick={() => setSelectedTargets([])}
              >
                선택 해제
              </button>
            )}
          </div>

          <div class="format-groups">
            {FORMAT_GROUPS.map((group) => {
              const allIds = [group.primary.id, ...group.extras.map((e) => e.id)]
              const checkedCount = allIds.filter((id) => selectedTargets.includes(id)).length
              const expanded = expandedGroups.includes(group.id)
              const hasExtras = group.extras.length > 0

              return (
                <section
                  key={group.id}
                  class={`format-group ${checkedCount > 0 ? "has-selection" : ""}`}
                >
                  <div class="group-row">
                    <label class="check-label primary-check">
                      <input
                        type="checkbox"
                        checked={selectedTargets.includes(group.primary.id)}
                        disabled={converting}
                        onChange={() => toggleTarget(group.primary.id)}
                      />
                      <span class="group-name">{group.name}</span>
                      <span class="variant-label">{group.primary.label}</span>
                      {group.primary.hint && (
                        <span class="variant-hint">{group.primary.hint}</span>
                      )}
                    </label>

                    <div class="group-right">
                      {checkedCount > 0 && (
                        <span class="count-pill">{checkedCount}</span>
                      )}
                      {hasExtras && (
                        <button
                          type="button"
                          class="fold-btn"
                          aria-expanded={expanded}
                          onClick={() => toggleGroupExpand(group.id)}
                        >
                          {expanded ? "접기" : "HDR"}
                        </button>
                      )}
                    </div>
                  </div>

                  {hasExtras && expanded && (
                    <div class="extra-list">
                      {group.extras.map((extra) => (
                        <label key={extra.id} class="check-label extra-check">
                          <input
                            type="checkbox"
                            checked={selectedTargets.includes(extra.id)}
                            disabled={converting}
                            onChange={() => toggleTarget(extra.id)}
                          />
                          <span>{extra.label}</span>
                        </label>
                      ))}
                    </div>
                  )}
                </section>
              )
            })}
          </div>

          <div class="options-fold">
            <button
              type="button"
              class="options-toggle"
              aria-expanded={optionsOpen || hasLargeImage}
              onClick={() => setOptionsOpen((v) => !v)}
            >
              <span>크기 제한 (선택)</span>
              <span class="options-summary">{maxEdge > 0 ? `${maxEdge}px` : "원본"}</span>
            </button>

            {(optionsOpen || hasLargeImage) && (
              <div class="options-body">
                {hasLargeImage && (
                  <p class="options-note">
                    50 MP 초과 이미지가 있어 브라우저 메모리 보호를 위해 리사이즈를 권장합니다.
                  </p>
                )}
                <div class="edge-pills">
                  {[
                    { value: 2048, label: "2048px" },
                    { value: 4096, label: "4096px" },
                    { value: 0, label: "원본" },
                  ].map((opt) => (
                    <button
                      key={opt.value}
                      type="button"
                      class={`pill-btn ${maxEdge === opt.value ? "active" : ""}`}
                      disabled={converting}
                      onClick={() => setMaxEdge(opt.value)}
                    >
                      {opt.label}
                    </button>
                  ))}
                </div>
              </div>
            )}
          </div>

          <div class="panel-footer">
            <div class="summary-line">
              {readyCount === 0
                ? "이미지를 추가해 주세요"
                : selectedTargets.length === 0
                  ? "포맷을 1개 이상 선택해 주세요"
                  : `이미지 ${readyCount}장 × 포맷 ${selectedTargets.length}개 = ${totalPlannedOutputs}개 파일`}
            </div>

            {converting && progress && (
              <div class="progress-wrap">
                <div
                  class="progress-bar"
                  style={{
                    width: `${progress.total > 0 ? Math.round((progress.done / progress.total) * 100) : 0}%`,
                  }}
                />
              </div>
            )}

            <button
              type="button"
              class="btn primary full"
              disabled={converting || readyCount === 0 || selectedTargets.length === 0}
              onClick={() => void handleConvertAll()}
            >
              {converting && progress
                ? `변환 중… (${progress.done}/${progress.total})`
                : "변환 시작"}
            </button>

            {completedOutputs > 0 && !converting && (
              <button
                type="button"
                class="btn secondary full"
                onClick={handleDownloadZip}
              >
                {completedOutputs === 1
                  ? "파일 다운로드"
                  : `ZIP 다운로드 (${completedOutputs}개)`}
              </button>
            )}
          </div>
        </aside>
      </div>
    </div>
  )
}
