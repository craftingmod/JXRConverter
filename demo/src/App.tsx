import {
  Check,
  Download,
  FolderOpen,
  FolderPlus,
  Globe,
  ImagePlus,
  Plus,
  Trash2,
  X,
} from "lucide-preact"
import { useEffect, useRef, useState } from "preact/hooks"
import appIconUrl from "../../assets/icons/hayase_yuuka.avif"
import { JxrcWebClient, MIME_BY_TARGET, type EngineInfo } from "./converter"
import { detectLang, MESSAGES, type Lang, type Messages } from "./i18n"
import {
  clearOutputDirHandle,
  clearStoredImages,
  deleteStoredImage,
  loadOutputDirHandle,
  loadPreferences,
  loadStoredImages,
  saveOutputDirHandle,
  savePreferences,
  saveStoredImage,
} from "./storage"
import { buildZip } from "./zip"

type PermissionStateLike = "granted" | "denied" | "prompt"

interface DirectoryHandleLike extends FileSystemDirectoryHandle {
  queryPermission?: (descriptor: {
    mode: "read" | "readwrite"
  }) => Promise<PermissionStateLike>
  requestPermission?: (descriptor: {
    mode: "read" | "readwrite"
  }) => Promise<PermissionStateLike>
}

interface WindowWithDirectoryPicker extends Window {
  showDirectoryPicker?: (options?: {
    id?: string
    mode?: "read" | "readwrite"
  }) => Promise<DirectoryHandleLike>
}

function isDirectoryPickerSupported(): boolean {
  return (
    typeof window !== "undefined" &&
    typeof (window as WindowWithDirectoryPicker).showDirectoryPicker ===
      "function"
  )
}

function createItemId(): string {
  if (
    typeof crypto !== "undefined" &&
    typeof crypto.randomUUID === "function"
  ) {
    return `img-${crypto.randomUUID()}`
  }
  return `img-${Date.now()}-${Math.random().toString(36).slice(2, 9)}`
}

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

const ALL_VARIANTS = new Map<
  TargetId,
  { group: FormatGroup; variant: FormatVariant }
>()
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
  data: Uint8Array | null
  url: string | null
  savedToDir: boolean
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

function rgbaToBlob(
  data: Uint8Array,
  width: number,
  height: number,
): Promise<Blob | null> {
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
    canvas.toBlob((blob) => resolve(blob), "image/webp", 0.85)
  })
}

function revokeItemUrls(item: ImageItem) {
  if (item.previewUrl) URL.revokeObjectURL(item.previewUrl)
  for (const out of item.outputs) {
    if (out.url) URL.revokeObjectURL(out.url)
  }
}

function buildOutputFileName(
  sourceName: string,
  targetId: TargetId,
  selectedTargets: TargetId[],
): string {
  const meta = MIME_BY_TARGET[targetId] ?? {
    mime: "application/octet-stream",
    ext: "bin",
  }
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

function getVariantLabel(id: TargetId, t: Messages): string {
  switch (id) {
    case "avif-gainmap":
    case "jxl-gainmap":
    case "jpeg-gainmap":
      return t.variantGainMap
    case "avif":
    case "png":
      return t.variantSdrSource
    case "avif-pq":
    case "jxl-pq":
    case "png-pq":
      return t.variantPq
    case "avif-hlg":
    case "jxl-hlg":
    case "png-hlg":
      return t.variantHlg
    case "jxl":
    case "jpeg":
    case "webp":
      return t.variantSdr
    case "jxl-linear":
      return t.variantLinearHdr
    case "jxl-scrgb":
      return t.variantScRgbHdr
  }
}

function getVariantHint(id: TargetId, t: Messages): string | undefined {
  if (id === "avif-gainmap") return t.hintGainMapCompat
  if (id === "jpeg") return t.hintToneMap
  return undefined
}

export function App() {
  const clientRef = useRef<JxrcWebClient | null>(null)
  const fileInputRef = useRef<HTMLInputElement | null>(null)
  const itemsRef = useRef<ImageItem[]>([])
  const clearVersionRef = useRef(0)
  const dragDepthRef = useRef(0)

  const [engineInfo, setEngineInfo] = useState<EngineInfo | null>(null)
  const [items, setItems] = useState<ImageItem[]>([])
  const [selectedTargets, setSelectedTargets] = useState<TargetId[]>([
    "avif-gainmap",
  ])
  const [expandedGroups, setExpandedGroups] = useState<string[]>([])
  const [maxEdge, setMaxEdge] = useState<number>(2048)
  const [keepExif, setKeepExif] = useState(false)
  const [optionsOpen, setOptionsOpen] = useState(false)
  const [dragging, setDragging] = useState(false)
  const [converting, setConverting] = useState(false)
  const [progress, setProgress] = useState<{
    done: number
    total: number
  } | null>(null)
  const [globalError, setGlobalError] = useState<string | null>(null)
  const [outputDirHandle, setOutputDirHandle] =
    useState<DirectoryHandleLike | null>(null)
  const [lang, setLang] = useState<Lang>(() => detectLang())
  const [prefsLoaded, setPrefsLoaded] = useState(false)

  const t = MESSAGES[lang]
  const isolated =
    typeof self !== "undefined" && Boolean(self.crossOriginIsolated)
  const canPickDirectory = isDirectoryPickerSupported()

  useEffect(() => {
    itemsRef.current = items
  }, [items])

  useEffect(() => {
    if (typeof document !== "undefined") {
      document.documentElement.lang = lang
    }
  }, [lang])

  useEffect(() => {
    const prefs = loadPreferences()
    if (prefs.lang === "ko" || prefs.lang === "en") {
      setLang(prefs.lang)
    }
    if (Array.isArray(prefs.selectedTargets)) {
      const valid = prefs.selectedTargets.filter((id): id is TargetId =>
        ALL_VARIANTS.has(id as TargetId),
      )
      setSelectedTargets(valid)
    }
    if (
      typeof prefs.maxEdge === "number" &&
      Number.isFinite(prefs.maxEdge) &&
      prefs.maxEdge >= 0
    ) {
      setMaxEdge(prefs.maxEdge)
    }
    if (typeof prefs.keepExif === "boolean") {
      setKeepExif(prefs.keepExif)
    }
    setPrefsLoaded(true)
  }, [])

  useEffect(() => {
    if (!prefsLoaded) return
    savePreferences({ selectedTargets, maxEdge, keepExif, lang })
  }, [prefsLoaded, selectedTargets, maxEdge, keepExif, lang])

  useEffect(() => {
    if (!canPickDirectory) return
    let cancelled = false
    void loadOutputDirHandle()
      .then((handle) => {
        if (!cancelled && handle) {
          setOutputDirHandle(handle as DirectoryHandleLike)
        }
      })
      .catch(() => {
        // Ignore IndexedDB handle restore errors
      })
    return () => {
      cancelled = true
    }
  }, [canPickDirectory])

  useEffect(() => {
    clientRef.current = new JxrcWebClient("/jxrc")
    let cancelled = false
    const startClearVersion = clearVersionRef.current

    void loadStoredImages()
      .then(async (records) => {
        if (
          cancelled ||
          records.length === 0 ||
          clearVersionRef.current !== startClearVersion
        ) {
          return
        }
        const restored: ImageItem[] = []
        for (const rec of records) {
          const bytes = new Uint8Array(await rec.bytes.arrayBuffer())
          if (cancelled || clearVersionRef.current !== startClearVersion) {
            for (const it of restored) revokeItemUrls(it)
            return
          }
          const previewUrl = rec.previewBlob
            ? URL.createObjectURL(rec.previewBlob)
            : null
          restored.push({
            id: rec.id,
            name: rec.name,
            bytes,
            size: rec.size,
            width: rec.width,
            height: rec.height,
            isHdr: rec.isHdr,
            hasGainMap: rec.hasGainMap,
            tooLarge: rec.tooLarge,
            previewUrl,
            status: "ready",
            statusText: null,
            error: null,
            outputs: [],
          })
        }
        setItems((prev) => {
          const existing = new Set(prev.map((it) => it.id))
          const unique = restored.filter((it) => {
            if (existing.has(it.id)) {
              revokeItemUrls(it)
              return false
            }
            return true
          })
          return [...unique, ...prev]
        })
      })
      .catch(() => {
        // Ignore IndexedDB unavailability (e.g. private browsing restrictions)
      })

    return () => {
      cancelled = true
      for (const item of itemsRef.current) revokeItemUrls(item)
      clientRef.current?.dispose()
      clientRef.current = null
    }
  }, [])

  function updateItem(
    id: string,
    patch: Partial<ImageItem> | ((prev: ImageItem) => Partial<ImageItem>),
  ) {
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
    if (!client) throw new Error(t.clientNotReady)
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
      id: createItemId(),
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
      statusText: t.analyzing,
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

        let previewBlob: Blob | null = null
        let previewUrl: string | null = null
        if (!tooLarge) {
          const preview = await client.preview(bytes, 384)
          const pw =
            typeof preview.info.width === "number" ? preview.info.width : 0
          const ph =
            typeof preview.info.height === "number" ? preview.info.height : 0
          if (pw > 0 && ph > 0) {
            previewBlob = await rgbaToBlob(preview.data, pw, ph)
            previewUrl = previewBlob ? URL.createObjectURL(previewBlob) : null
          }
        }

        const isHdr = Boolean(info.hdr)
        const hasGainMap = Boolean(info.gainmap)

        updateItem(placeholder.id, {
          bytes,
          width: w,
          height: h,
          isHdr,
          hasGainMap,
          tooLarge,
          previewUrl,
          status: "ready",
          statusText: null,
          error: null,
        })

        void saveStoredImage({
          id: placeholder.id,
          name: file.name,
          size: file.size,
          width: w,
          height: h,
          isHdr,
          hasGainMap,
          tooLarge,
          bytes: new Blob([bytes]),
          previewBlob,
          createdAt: Date.now() + i,
        }).catch(() => {
          // Ignore quota / persistence failures so in-memory usage still works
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
    void deleteStoredImage(id).catch(() => {})
  }

  function clearAll() {
    clearVersionRef.current++
    for (const item of itemsRef.current) revokeItemUrls(item)
    setItems([])
    setProgress(null)
    setGlobalError(null)
    void clearStoredImages().catch(() => {})
  }

  function toggleTarget(id: TargetId) {
    setSelectedTargets((prev) =>
      prev.includes(id) ? prev.filter((t) => t !== id) : [...prev, id],
    )
  }

  function toggleGroupExpand(groupId: string) {
    setExpandedGroups((prev) =>
      prev.includes(groupId)
        ? prev.filter((g) => g !== groupId)
        : [...prev, groupId],
    )
  }

  function openFilePicker() {
    fileInputRef.current?.click()
  }

  async function pickOutputDirectory() {
    const picker = (window as WindowWithDirectoryPicker).showDirectoryPicker
    if (!picker) return
    setGlobalError(null)
    try {
      const handle = await picker({ id: "jxrc-output", mode: "readwrite" })
      setOutputDirHandle(handle)
      void saveOutputDirHandle(handle).catch(() => {})
    } catch (err) {
      if (err instanceof DOMException && err.name === "AbortError") return
      setGlobalError(err instanceof Error ? err.message : String(err))
    }
  }

  async function ensureDirPermission(
    dir: DirectoryHandleLike,
  ): Promise<boolean> {
    if (typeof dir.queryPermission === "function") {
      const status = await dir.queryPermission({ mode: "readwrite" })
      if (status === "granted") return true
    }
    if (typeof dir.requestPermission === "function") {
      const status = await dir.requestPermission({ mode: "readwrite" })
      return status === "granted"
    }
    return true
  }

  async function writeFileToDirectory(
    dir: DirectoryHandleLike,
    fileName: string,
    data: Uint8Array,
  ): Promise<void> {
    const fileHandle = await dir.getFileHandle(fileName, { create: true })
    const writable = await fileHandle.createWritable()
    await writable.write(new Blob([new Uint8Array(data)]))
    await writable.close()
  }

  async function handleConvertAll() {
    const targets = selectedTargets
    const queue = itemsRef.current.filter(
      (it) => it.bytes.byteLength > 0 && it.status !== "loading",
    )
    if (queue.length === 0 || targets.length === 0 || converting) return

    setGlobalError(null)

    const targetDir = outputDirHandle
    if (targetDir) {
      try {
        const granted = await ensureDirPermission(targetDir)
        if (!granted) {
          setGlobalError(t.dirPermissionDenied)
          return
        }
      } catch (err) {
        setGlobalError(err instanceof Error ? err.message : String(err))
        return
      }
    }

    setConverting(true)
    const totalJobs = queue.length * targets.length
    let doneJobs = 0
    const usedDirNames = new Set<string>()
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
      for (const old of item.outputs) {
        if (old.url) URL.revokeObjectURL(old.url)
      }
      updateItem(item.id, {
        status: "converting",
        statusText: t.convertingProgress(0, targets.length),
        error: null,
        outputs: [],
      })

      let session = null as Awaited<
        ReturnType<JxrcWebClient["createSession"]>
      > | null
      const nextOutputs: ConvertedOutput[] = []
      const failures: string[] = []

      try {
        session = await client.createSession(item.bytes)
        for (let idx = 0; idx < targets.length; idx++) {
          const targetId = targets[idx]!
          const entry = ALL_VARIANTS.get(targetId)
          if (!entry) continue
          const meta = MIME_BY_TARGET[targetId] ?? {
            mime: "application/octet-stream",
            ext: "bin",
          }
          updateItem(item.id, {
            statusText: t.convertingFormat(
              entry.group.name,
              idx + 1,
              targets.length,
            ),
          })
          try {
            const started = performance.now()
            const result = await session.convert({
              ...entry.variant.options,
              ...(maxEdge > 0 ? { maxEdge } : {}),
              keepExif,
            })
            const elapsedMs = Math.round(performance.now() - started)
            const data = new Uint8Array(result.data)
            const baseFileName = buildOutputFileName(
              item.name,
              targetId,
              targets,
            )

            if (targetDir) {
              const uniqueName = dedupeFileName(baseFileName, usedDirNames)
              await writeFileToDirectory(targetDir, uniqueName, data)
              nextOutputs.push({
                targetId,
                label: `${entry.group.name}${targets.length > 1 ? ` · ${entry.variant.label}` : ""}`,
                fileName: uniqueName,
                mime: meta.mime,
                data: null,
                url: null,
                savedToDir: true,
                size: data.byteLength,
                elapsedMs,
              })
            } else {
              const blob = new Blob([data], { type: meta.mime })
              nextOutputs.push({
                targetId,
                label: `${entry.group.name}${targets.length > 1 ? ` · ${entry.variant.label}` : ""}`,
                fileName: baseFileName,
                mime: meta.mime,
                data,
                url: URL.createObjectURL(blob),
                savedToDir: false,
                size: data.byteLength,
                elapsedMs,
              })
            }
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
          error: t.partialFailure(failures.join(" / ")),
        })
      } else {
        updateItem(item.id, {
          status: "error",
          statusText: null,
          outputs: [],
          error: failures.join(" / ") || t.conversionFailed,
        })
      }
    }

    setConverting(false)
  }

  function handleDownloadZip() {
    const usedNames = new Set<string>()
    const downloadable = itemsRef.current.flatMap((item) =>
      item.outputs.filter(
        (out): out is ConvertedOutput & { data: Uint8Array; url: string } =>
          Boolean(out.data && out.url),
      ),
    )
    if (downloadable.length === 0) return

    if (downloadable.length === 1) {
      const only = downloadable[0]!
      const a = document.createElement("a")
      a.href = only.url
      a.download = only.fileName
      a.click()
      return
    }

    const entries = downloadable.map((out) => ({
      name: dedupeFileName(out.fileName, usedNames),
      data: out.data,
    }))
    const zipBlob = buildZip(entries)
    const zipUrl = URL.createObjectURL(zipBlob)
    const a = document.createElement("a")
    a.href = zipUrl
    a.download = "converted-images.zip"
    a.click()
    window.setTimeout(() => URL.revokeObjectURL(zipUrl), 10_000)
  }

  const readyCount = items.filter(
    (it) => it.bytes.byteLength > 0 && it.status !== "loading",
  ).length
  const totalPlannedOutputs = readyCount * selectedTargets.length
  const downloadableOutputs = items.reduce(
    (sum, it) =>
      sum + it.outputs.filter((out) => Boolean(out.data && out.url)).length,
    0,
  )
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
          <a
            class="brand-identity"
            href="https://github.com/craftingmod/JXRConverter"
            target="_blank"
            rel="noopener noreferrer"
          >
            <span class="brand-mark" aria-hidden="true">
              <img src={appIconUrl} alt="" width="34" height="34" />
            </span>
            <h1>Yuuka</h1>
          </a>
          <span class="subtitle">
            {t.subtitle}
            {engineInfo ? ` · v${engineInfo.version}` : ""}
          </span>
        </div>

        <div class="topbar-actions">
          <button
            type="button"
            class="btn ghost lang-btn"
            aria-label={lang === "ko" ? "Switch to English" : "한국어로 전환"}
            title={lang === "ko" ? "Switch to English" : "한국어로 전환"}
            onClick={() => setLang((prev) => (prev === "ko" ? "en" : "ko"))}
          >
            <Globe size={15} strokeWidth={1.9} aria-hidden="true" />
            <span class="lang-code">{lang === "ko" ? "EN" : "KO"}</span>
          </button>
          {items.length > 0 && (
            <button
              type="button"
              class="btn ghost danger-ghost"
              aria-label={t.clearList}
              title={t.clearList}
              disabled={converting}
              onClick={clearAll}
            >
              <Trash2 size={16} strokeWidth={1.9} aria-hidden="true" />
              <span class="btn-label">{t.clearList}</span>
            </button>
          )}
          <button
            type="button"
            class="btn secondary"
            aria-label={t.addImages}
            title={t.addImages}
            disabled={converting}
            onClick={openFilePicker}
          >
            <ImagePlus size={16} strokeWidth={1.9} aria-hidden="true" />
            <span class="btn-label">{t.addImages}</span>
          </button>
        </div>
      </header>

      {!isolated && (
        <div class="banner warn">
          {t.isolationWarnBefore} <code>bun run dev</code> {t.isolationWarnOr}{" "}
          <code>_headers</code>
          {lang === "ko" ? t.isolationWarnAfter : ` ${t.isolationWarnAfter}`}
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
                <ImagePlus size={22} strokeWidth={1.75} />
              </span>
              <strong>{t.dropTitle}</strong>
              <span class="drop-hint">{t.dropHint}</span>
            </button>
          ) : (
            <div class="image-grid">
              {items.map((item) => {
                const dimText =
                  item.width && item.height
                    ? `${item.width} × ${item.height}`
                    : null
                return (
                  <article key={item.id} class={`card status-${item.status}`}>
                    <div class="thumb-wrap">
                      {item.previewUrl ? (
                        <img
                          class="thumb"
                          src={item.previewUrl}
                          alt={item.name}
                        />
                      ) : (
                        <div class="thumb-placeholder">
                          {item.status === "loading"
                            ? t.loadingThumb
                            : item.tooLarge
                              ? t.tooLargeThumb
                              : t.noPreview}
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
                        aria-label={t.removeLabel(item.name)}
                        disabled={converting && item.status === "converting"}
                        onClick={() => removeItem(item.id)}
                      >
                        <X size={14} strokeWidth={2.2} aria-hidden="true" />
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
                        <div class="card-status muted">
                          {item.statusText ?? t.analyzing}
                        </div>
                      )}
                      {item.status === "converting" && (
                        <div class="card-status accent">
                          {item.statusText ?? t.converting}
                        </div>
                      )}
                      {item.error && (
                        <div class="card-status error" title={item.error}>
                          {item.error}
                        </div>
                      )}

                      {item.outputs.length > 0 && (
                        <div class="output-chips">
                          {item.outputs.map((out) =>
                            out.savedToDir || !out.url ? (
                              <span
                                key={out.targetId}
                                class="output-chip saved"
                                title={t.savedToDirTooltip(
                                  out.fileName,
                                  formatBytes(out.size),
                                  out.elapsedMs,
                                )}
                              >
                                <span>{out.label}</span>
                                <span class="chip-size">
                                  {formatBytes(out.size)}
                                  <Check
                                    size={11}
                                    strokeWidth={2.5}
                                    aria-hidden="true"
                                  />
                                </span>
                              </span>
                            ) : (
                              <a
                                key={out.targetId}
                                class="output-chip"
                                href={out.url}
                                download={out.fileName}
                                title={`${out.fileName} (${formatBytes(out.size)}, ${out.elapsedMs}ms)`}
                              >
                                <span>{out.label}</span>
                                <span class="chip-size">
                                  {formatBytes(out.size)}
                                </span>
                              </a>
                            ),
                          )}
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
                <span class="add-tile-plus" aria-hidden="true">
                  <Plus size={20} strokeWidth={1.8} />
                </span>
                <span>{t.addImages}</span>
              </button>
            </div>
          )}

          {dragging && (
            <div class="drag-overlay">
              <span>{t.dragOverlay}</span>
            </div>
          )}
        </main>

        <aside class="panel">
          <div class="panel-header">
            <h2>{t.formatsTitle}</h2>
            {selectedTargets.length > 0 && (
              <button
                type="button"
                class="link-btn"
                disabled={converting}
                onClick={() => setSelectedTargets([])}
              >
                {t.clearSelection}
              </button>
            )}
          </div>

          <div class="format-groups">
            {FORMAT_GROUPS.map((group) => {
              const allIds = [
                group.primary.id,
                ...group.extras.map((e) => e.id),
              ]
              const checkedCount = allIds.filter((id) =>
                selectedTargets.includes(id),
              ).length
              const expanded = expandedGroups.includes(group.id)
              const hasExtras = group.extras.length > 0
              const primaryHint = getVariantHint(group.primary.id, t)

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
                      <span class="variant-label">
                        {getVariantLabel(group.primary.id, t)}
                      </span>
                      {primaryHint && (
                        <span class="variant-hint">{primaryHint}</span>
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
                          {expanded ? t.collapse : t.hdrExtras}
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
                          <span>{getVariantLabel(extra.id, t)}</span>
                        </label>
                      ))}
                    </div>
                  )}
                </section>
              )
            })}
          </div>

          <div class="options-fold">
            <label class="check-label exif-check">
              <input
                type="checkbox"
                checked={keepExif}
                disabled={converting}
                onChange={(e) =>
                  setKeepExif((e.currentTarget as HTMLInputElement).checked)
                }
              />
              <span>{t.keepExif}</span>
            </label>
          </div>

          <div class="options-fold">
            <button
              type="button"
              class="options-toggle"
              aria-expanded={optionsOpen || hasLargeImage}
              onClick={() => setOptionsOpen((v) => !v)}
            >
              <span>{t.sizeLimit}</span>
              <span class="options-summary">
                {maxEdge > 0 ? `${maxEdge}px` : t.original}
              </span>
            </button>

            {(optionsOpen || hasLargeImage) && (
              <div class="options-body">
                {hasLargeImage && (
                  <p class="options-note">{t.largeImageNote}</p>
                )}
                <div class="edge-pills">
                  {[
                    { value: 2048, label: "2048px" },
                    { value: 4096, label: "4096px" },
                    { value: 0, label: t.original },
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
            {canPickDirectory && (
              <div class="dir-picker-row">
                {outputDirHandle ? (
                  <div class="dir-active">
                    <button
                      type="button"
                      class="dir-name-btn"
                      disabled={converting}
                      title={t.changeDirTooltip(outputDirHandle.name)}
                      onClick={() => void pickOutputDirectory()}
                    >
                      <FolderOpen
                        size={14}
                        strokeWidth={1.9}
                        aria-hidden="true"
                      />
                      <span>{outputDirHandle.name}</span>
                    </button>
                    <button
                      type="button"
                      class="link-btn"
                      disabled={converting}
                      onClick={() => {
                        setOutputDirHandle(null)
                        void clearOutputDirHandle().catch(() => {})
                      }}
                    >
                      {t.releaseDir}
                    </button>
                  </div>
                ) : (
                  <button
                    type="button"
                    class="dir-picker-btn"
                    disabled={converting}
                    onClick={() => void pickOutputDirectory()}
                  >
                    <FolderPlus
                      size={14}
                      strokeWidth={1.9}
                      aria-hidden="true"
                    />
                    <span>{t.pickDir}</span>
                  </button>
                )}
              </div>
            )}

            <div class="summary-line">
              {readyCount === 0
                ? t.summaryEmpty
                : selectedTargets.length === 0
                  ? t.summaryNoFormat
                  : t.summaryReady(
                      readyCount,
                      selectedTargets.length,
                      totalPlannedOutputs,
                    )}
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
              disabled={
                converting || readyCount === 0 || selectedTargets.length === 0
              }
              onClick={() => void handleConvertAll()}
            >
              {converting && progress
                ? t.convertingButton(progress.done, progress.total)
                : t.startConvert}
            </button>

            {downloadableOutputs > 0 && !converting && (
              <button
                type="button"
                class="btn secondary full"
                onClick={handleDownloadZip}
              >
                <Download size={15} strokeWidth={1.9} aria-hidden="true" />
                <span>
                  {downloadableOutputs === 1
                    ? t.downloadFile
                    : t.downloadZip(downloadableOutputs)}
                </span>
              </button>
            )}
          </div>
        </aside>
      </div>

      <footer class="app-footer">
        <p>
          {t.footerMobile}
          <span class="footer-sep" aria-hidden="true">
            {" "}
            ·{" "}
          </span>
          {t.footerErrors}
        </p>
        <p class="footer-credit">
          {t.footerPoweredBy}{" "}
          <a
            href="https://github.com/zmz125000/JXRConverter"
            target="_blank"
            rel="noopener noreferrer"
          >
            JXRConverter
          </a>
          <span class="footer-sep" aria-hidden="true">
            {" "}
            ·{" "}
          </span>
          {t.footerDisclaimer}
        </p>
        <p class="footer-credit">{t.footerLogoDisclaimer}</p>
      </footer>
    </div>
  )
}
