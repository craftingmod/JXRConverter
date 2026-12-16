import { Worker } from "node:worker_threads"
import { JxrcError } from "./errors.js"
import type { Backend } from "./native.js"
import type { Request } from "./wasm-worker.js"

interface Session {
  id: number
  busy: boolean
}

interface Reply {
  id: number
  result?: unknown
  error?: { code: string; message: string }
}

function cancelled() {
  return new JxrcError("JXRC_ERR_CANCELLED", "Operation cancelled")
}

function startWorker(entry: string) {
  const url = new URL("./wasm-worker.js", import.meta.url)
  // Reject unsupported runtimes before Emscripten starts its pthread pool.
  const { WebAssembly } = globalThis as typeof globalThis & {
    WebAssembly?: { validate(bytes: Uint8Array): boolean }
  }
  // Minimal module declaring a one-page i64 memory.
  if (!WebAssembly?.validate(Uint8Array.of(0, 97, 115, 109, 1, 0, 0, 0, 5, 3, 1, 4, 1))) {
    throw new Error("Memory64 is required. Use a Memory64-capable runtime such as Node.js 24+.")
  }
  return new Worker(url, {
    workerData: entry,
    execArgv: process.execArgv.filter((arg) => !arg.startsWith("--input-type")),
  })
}

export async function loadWasm(entry: string): Promise<Backend> {
  const worker = startWorker(entry)
  let nextId = 0
  let failure: JxrcError | undefined
  const pending = new Map<
    number,
    {
      resolve(value: unknown): void
      reject(reason: Error): void
    }
  >()
  function fail(reason: unknown) {
    failure ??= new JxrcError("JXRC_NOT_LOADED", "Wasm worker stopped: " + String(reason), reason)
    for (const job of pending.values()) job.reject(failure)
    pending.clear()
  }
  worker.on("error", fail)
  worker.on("exit", fail)
  worker.on("message", ({ id, result, error }: Reply) => {
    const job = pending.get(id)
    if (!job) return
    pending.delete(id)
    if (!pending.size) worker.unref()
    if (error) job.reject(new JxrcError(error.code, error.message))
    else job.resolve(result)
  })

  function request<T>(message?: Omit<Request, "id">, token?: unknown): Promise<T> {
    if (failure) return Promise.reject(failure)
    const signal = token as Int32Array | null
    if (signal && Atomics.load(signal, 0)) return Promise.reject(cancelled())
    // The worker sends id 0 once it has initialized the engine.
    const id = nextId++
    return new Promise<T>((resolve, reject) => {
      worker.ref()
      pending.set(id, {
        resolve: (value) =>
          signal && Atomics.load(signal, 0) ? reject(cancelled()) : resolve(value as T),
        reject,
      })
      try {
        if (message) worker.postMessage({ ...message, id, cancelled: signal ?? undefined })
      } catch (error) {
        pending.delete(id)
        if (!pending.size) worker.unref()
        reject(error)
      }
    })
  }

  const { version, abi } = await request<{ version: string; abi: number }>()
  async function bytes(message: Omit<Request, "id">, token: unknown) {
    const { data, metaJson } = await request<{ data: Uint8Array; metaJson: string }>(message, token)
    return {
      metaJson,
      data: Buffer.from(data.buffer, data.byteOffset, data.byteLength),
    }
  }
  function destroy(session: number) {
    if (!failure) worker.postMessage({ id: 0, op: "destroy", session })
  }
  const finalizer = new FinalizationRegistry(destroy)
  async function convertSession(
    handle: unknown,
    options: string | null,
    token: unknown,
    op: "convert" | "animation",
  ) {
    const session = handle as Session
    if (!session?.id) throw new JxrcError("JXRC_SESSION_CLOSED", "ConversionSession is closed")
    if (session.busy) throw new JxrcError("JXRC_SESSION_BUSY", "ConversionSession is busy")
    session.busy = true
    try {
      return await bytes({ op, options, session: session.id }, token)
    } finally {
      session.busy = false
    }
  }
  return {
    version: () => version,
    abiVersion: () => abi,
    createCancelToken: () => new Int32Array(new SharedArrayBuffer(4)),
    cancelToken: (token) => {
      Atomics.store(token as Int32Array, 0, 1)
    },
    inspectBytes: (input) => request<string>({ op: "inspect", input }),
    previewBytes: (input, maxEdge, token) => bytes({ op: "preview", input, maxEdge }, token),
    convertBytes: (input, options, token) => bytes({ op: "convert", input, options }, token),
    async sessionCreateBytes(input) {
      const id = await request<number>({ op: "create", input })
      const session = { id, busy: false }
      finalizer.register(session, id, session)
      return session
    },
    sessionConvertBytes: (handle, options, token) =>
      convertSession(handle, options, token, "convert"),
    sessionConvertAnimationBytes: (handle, options, token) =>
      convertSession(handle, options, token, "animation"),
    sessionDestroy(handle) {
      const session = handle as Session
      if (session.busy) throw new JxrcError("JXRC_SESSION_BUSY", "ConversionSession is busy")
      finalizer.unregister(session)
      destroy(session.id)
      session.id = 0
    },
  }
}
