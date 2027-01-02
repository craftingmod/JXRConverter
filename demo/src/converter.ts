export interface ConvertResult {
  data: Uint8Array
  info: Record<string, unknown>
}

export interface EngineInfo {
  version: string
  abiVersion: number
}

export interface ConversionSession {
  convert(options: Record<string, unknown>): Promise<ConvertResult>
  close(): Promise<void>
}

interface PendingRequest {
  resolve: (value: unknown) => void
  reject: (reason: unknown) => void
}

interface WorkerResponse {
  id: number
  result?: unknown
  error?: { message: string; status?: number }
}

export class JxrcWebClient {
  private worker: Worker | null = null
  private nextId = 1
  private pending = new Map<number, PendingRequest>()
  private readonly workerUrl: string

  constructor(baseUrl = "/jxrc") {
    this.workerUrl = `${baseUrl.replace(/\/+$/, "")}/worker.mjs`
  }

  private ensureWorker(): Worker {
    if (this.worker) return this.worker

    if (!self.crossOriginIsolated) {
      throw new Error(
        "Cross-Origin Isolation(COOP/COEP)이 활성화되지 않아 SharedArrayBuffer를 사용할 수 없습니다.",
      )
    }

    const worker = new Worker(this.workerUrl, { type: "module" })
    worker.onmessage = (event: MessageEvent<WorkerResponse>) => {
      const { id, result, error } = event.data
      const entry = this.pending.get(id)
      if (!entry) return
      this.pending.delete(id)
      if (error) {
        entry.reject(new Error(error.message))
      } else {
        entry.resolve(result)
      }
    }
    worker.onerror = (event) => {
      const err = new Error(event.message || "JXRConverter Worker 오류")
      for (const entry of this.pending.values()) {
        entry.reject(err)
      }
      this.pending.clear()
    }
    this.worker = worker
    return worker
  }

  private call<T>(payload: Record<string, unknown>): Promise<T> {
    const worker = this.ensureWorker()
    const id = this.nextId++
    return new Promise<T>((resolve, reject) => {
      this.pending.set(id, {
        resolve: resolve as (value: unknown) => void,
        reject,
      })
      worker.postMessage({ id, ...payload })
    })
  }

  ready(): Promise<EngineInfo> {
    return this.call<EngineInfo>({ op: "init" })
  }

  inspect(input: Uint8Array): Promise<Record<string, unknown>> {
    return this.call<Record<string, unknown>>({ op: "inspect", input })
  }

  preview(input: Uint8Array, maxEdge = 512): Promise<ConvertResult> {
    return this.call<ConvertResult>({ op: "preview", input, maxEdge })
  }

  convert(
    input: Uint8Array,
    options: Record<string, unknown>,
  ): Promise<ConvertResult> {
    return this.call<ConvertResult>({ op: "convert", input, options })
  }

  async createSession(input: Uint8Array): Promise<ConversionSession> {
    const sessionId = await this.call<number>({ op: "createSession", input })
    let closed = false
    return {
      convert: (options: Record<string, unknown>) =>
        this.call<ConvertResult>({ op: "convert", sessionId, options }),
      close: async () => {
        if (closed) return
        closed = true
        await this.call<null>({ op: "closeSession", sessionId })
      },
    }
  }

  dispose(): void {
    if (!this.worker) return
    const err = new Error("WebClient가 종료되었습니다.")
    for (const entry of this.pending.values()) {
      entry.reject(err)
    }
    this.pending.clear()
    this.worker.terminate()
    this.worker = null
  }
}

export const MIME_BY_TARGET: Record<string, { mime: string; ext: string }> = {
  "avif-gainmap": { mime: "image/avif", ext: "avif" },
  "avif-pq": { mime: "image/avif", ext: "avif" },
  "avif-hlg": { mime: "image/avif", ext: "avif" },
  avif: { mime: "image/avif", ext: "avif" },
  "jxl-gainmap": { mime: "image/jxl", ext: "jxl" },
  "jxl-linear": { mime: "image/jxl", ext: "jxl" },
  "jxl-scrgb": { mime: "image/jxl", ext: "jxl" },
  "jxl-pq": { mime: "image/jxl", ext: "jxl" },
  "jxl-hlg": { mime: "image/jxl", ext: "jxl" },
  jxl: { mime: "image/jxl", ext: "jxl" },
  "jpeg-gainmap": { mime: "image/jpeg", ext: "jpg" },
  jpeg: { mime: "image/jpeg", ext: "jpg" },
  "png-pq": { mime: "image/png", ext: "png" },
  "png-hlg": { mime: "image/png", ext: "png" },
  png: { mime: "image/png", ext: "png" },
  webp: { mime: "image/webp", ext: "webp" },
}
