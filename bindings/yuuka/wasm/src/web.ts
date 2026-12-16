import {
  CorePipeline,
  JxrcError,
  concurrency,
  normalizeError,
  type AvifChroma,
  type AvifOptions,
  type ConvertMeta,
  type EngineBackend,
  type ExportColorSpace,
  type GainMapConfig,
  type GainMapReconstruction,
  type ImageInfo,
  type JpegOptions,
  type JxlOptions,
  type PipelineRuntime,
  type PngOptions,
  type Preset,
  type PreviewResult,
  type RawControls,
  type SdrColorMapping,
  type SdrToneMapper,
  type ToBufferOptions,
  type ToBufferResult,
  type ToneMapOptions,
  type TransparencyBackground,
  type WebpOptions,
} from "../../core/dist/index.js"

export { CorePipeline, JxrcError, concurrency }
export type {
  AvifChroma,
  AvifOptions,
  ConvertMeta,
  ExportColorSpace,
  GainMapConfig,
  GainMapReconstruction,
  ImageInfo,
  JpegOptions,
  JxlOptions,
  PngOptions,
  Preset,
  PreviewResult,
  RawControls,
  SdrColorMapping,
  SdrToneMapper,
  ToBufferOptions,
  ToBufferResult,
  ToneMapOptions,
  TransparencyBackground,
  WebpOptions,
}

export interface WebConvertResult {
  data: Uint8Array
  info: Record<string, unknown>
}

export interface WebSession {
  convert(options?: Record<string, unknown>): Promise<WebConvertResult>
  convertAnimation(options?: Record<string, unknown>): Promise<WebConvertResult>
  close(): Promise<void>
}

export interface WebConverter {
  ready(): Promise<{ version: string; abiVersion: number }>
  inspect(input: Uint8Array): Promise<Record<string, unknown>>
  preview(input: Uint8Array, maxEdge?: number): Promise<WebConvertResult>
  convert(input: Uint8Array, options?: Record<string, unknown>): Promise<WebConvertResult>
  convertAnimation(input: Uint8Array, options?: Record<string, unknown>): Promise<WebConvertResult>
  createSession(input: Uint8Array): Promise<WebSession>
  dispose(): void
}

export interface WebConverterOptions {
  /** Base URL path where `worker.mjs`, `index.mjs`, `jxrc.mjs`, and `jxrc.wasm` are served. Defaults to `"/jxrc"`. */
  baseUrl?: string
  /** Explicit URL to `worker.mjs`. Overrides `baseUrl` when set. */
  workerUrl?: string | URL
  /**
   * Transfer `input.buffer` to the worker without copying (detaches the caller's `Uint8Array`).
   * Only safe when `input` spans its entire underlying `ArrayBuffer` and is not reused after the call.
   */
  transferInput?: boolean
}

export interface YuukaWebFn {
  (input: Uint8Array): CorePipeline<Uint8Array>
  concurrency: typeof concurrency
  ready(): Promise<{ version: string; abiVersion: number }>
  dispose(): void
  readonly raw: WebConverter
  JxrcError: typeof JxrcError
  CorePipeline: typeof CorePipeline
}

interface WorkerMessageEvent {
  data: {
    id: number
    result?: unknown
    error?: { message: string; status?: number }
  }
}

interface WorkerLike {
  onmessage: ((event: WorkerMessageEvent) => void) | null
  onerror: ((event: { message?: string }) => void) | null
  postMessage(message: unknown, transfer?: ArrayBuffer[]): void
  terminate(): void
}

type WorkerConstructor = new (url: string | URL, options: { type: "module" }) => WorkerLike

function resolveWorkerUrl(options: WebConverterOptions): string | URL {
  if (options.workerUrl) return options.workerUrl
  const base = (options.baseUrl ?? "/jxrc").replace(/\/+$/, "")
  return `${base}/worker.mjs`
}

function canTransferWholeBuffer(input: Uint8Array): boolean {
  return input.byteOffset === 0 && input.byteLength === input.buffer.byteLength
}

/**
 * Creates a Promise-based low-level browser client backed by a dedicated Module Worker running `jxrc.wasm`.
 */
export function createWebConverter(options: WebConverterOptions = {}): WebConverter {
  const WorkerCtor = (globalThis as { Worker?: WorkerConstructor }).Worker
  if (!WorkerCtor) {
    throw new Error("Web Workers are not available in this environment")
  }

  const worker = new WorkerCtor(resolveWorkerUrl(options), { type: "module" })
  const pending = new Map<
    number,
    { resolve: (value: unknown) => void; reject: (reason: unknown) => void }
  >()
  let nextId = 1
  let disposed = false

  function rejectAll(reason: Error) {
    for (const entry of pending.values()) {
      entry.reject(reason)
    }
    pending.clear()
  }

  worker.onmessage = ({ data }) => {
    const entry = pending.get(data.id)
    if (!entry) return
    pending.delete(data.id)
    if (data.error) {
      entry.reject(Object.assign(new Error(data.error.message), { status: data.error.status }))
    } else {
      entry.resolve(data.result)
    }
  }

  worker.onerror = (event) => {
    rejectAll(new Error(event.message || "JXRConverter worker error"))
  }

  function call<T>(payload: Record<string, unknown>, input?: Uint8Array): Promise<T> {
    if (disposed) return Promise.reject(new Error("WebConverter has been disposed"))
    const id = nextId++
    const transfer: ArrayBuffer[] = []
    if (
      options.transferInput &&
      input &&
      canTransferWholeBuffer(input) &&
      input.buffer instanceof ArrayBuffer
    ) {
      transfer.push(input.buffer)
    }
    return new Promise<T>((resolve, reject) => {
      pending.set(id, {
        resolve: resolve as (value: unknown) => void,
        reject,
      })
      worker.postMessage({ id, ...payload }, transfer)
    })
  }

  return {
    ready: () => call<{ version: string; abiVersion: number }>({ op: "init" }),
    inspect: (input) => call<Record<string, unknown>>({ op: "inspect", input }, input),
    preview: (input, maxEdge = 384) =>
      call<WebConvertResult>({ op: "preview", input, maxEdge }, input),
    convert: (input, convertOptions = {}) =>
      call<WebConvertResult>({ op: "convert", input, options: convertOptions }, input),
    convertAnimation: (input, convertOptions = {}) =>
      call<WebConvertResult>({ op: "convertAnimation", input, options: convertOptions }, input),
    async createSession(input) {
      const sessionId = await call<number>({ op: "createSession", input }, input)
      return {
        convert: (convertOptions = {}) =>
          call<WebConvertResult>({ op: "convert", sessionId, options: convertOptions }),
        convertAnimation: (convertOptions = {}) =>
          call<WebConvertResult>({ op: "convertAnimation", sessionId, options: convertOptions }),
        close: () => call<void>({ op: "closeSession", sessionId }),
      }
    },
    dispose() {
      if (disposed) return
      disposed = true
      rejectAll(new Error("WebConverter has been disposed"))
      worker.terminate()
    },
  }
}

function parseOptionsJson(optionsJson: string | null): Record<string, unknown> {
  return optionsJson ? (JSON.parse(optionsJson) as Record<string, unknown>) : {}
}

/**
 * Creates a sharp-style fluent `yuuka(uint8Array)` pipeline factory for browsers (e.g. React),
 * backed by a dedicated Module Worker running `jxrc.wasm`.
 */
export function createYuuka(options: WebConverterOptions = {}): YuukaWebFn {
  const converter = createWebConverter(options)
  let cachedInfo: { version: string; abiVersion: number } | null = null

  const backend: EngineBackend<Uint8Array> = {
    version: () => cachedInfo?.version ?? "wasm",
    abiVersion: () => cachedInfo?.abiVersion ?? 1,
    createCancelToken: () => null,
    cancelToken: () => {},
    inspectBytes: async (input) => JSON.stringify(await converter.inspect(input)),
    previewBytes: async (input, maxEdge) => {
      const res = await converter.preview(input, maxEdge)
      return { data: res.data, metaJson: JSON.stringify(res.info) }
    },
    convertBytes: async (input, optionsJson) => {
      const res = await converter.convert(input, parseOptionsJson(optionsJson))
      return { data: res.data, metaJson: JSON.stringify(res.info) }
    },
    sessionCreateBytes: (input) => converter.createSession(input),
    sessionConvertBytes: async (handle, optionsJson) => {
      const res = await (handle as WebSession).convert(parseOptionsJson(optionsJson))
      return { data: res.data, metaJson: JSON.stringify(res.info) }
    },
    sessionConvertAnimationBytes: async (handle, optionsJson) => {
      const res = await (handle as WebSession).convertAnimation(parseOptionsJson(optionsJson))
      return { data: res.data, metaJson: JSON.stringify(res.info) }
    },
    sessionDestroy: (handle) => {
      void (handle as WebSession).close().catch(() => {})
    },
  }

  const runtime: PipelineRuntime<Uint8Array> = {
    backend,
    withAbortSignal(signal, fn) {
      if (signal?.aborted) {
        return Promise.reject(new JxrcError("JXRC_ERR_CANCELLED", "Operation cancelled"))
      }
      return Promise.resolve()
        .then(() => fn(null))
        .catch((e: unknown) => {
          throw normalizeError(e)
        })
    },
  }

  function yuuka(input: Uint8Array): CorePipeline<Uint8Array> {
    if (!(input instanceof Uint8Array)) {
      throw new JxrcError("JXRC_ERR_INVALID_ARG", "Input must be a Uint8Array")
    }
    return new CorePipeline<Uint8Array>(input, runtime)
  }

  return Object.assign(yuuka, {
    concurrency,
    ready: async () => {
      cachedInfo = await converter.ready()
      return cachedInfo
    },
    dispose: () => converter.dispose(),
    raw: converter,
    JxrcError,
    CorePipeline,
  })
}
