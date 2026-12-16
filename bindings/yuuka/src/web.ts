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
 * Creates a Promise-based browser client backed by a dedicated Module Worker running `jxrc.wasm`.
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
