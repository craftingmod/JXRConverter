import { parentPort, workerData } from "node:worker_threads"
import { pathToFileURL } from "node:url"

export interface Request {
  id: number
  op: "inspect" | "preview" | "convert" | "create" | "animation" | "destroy"
  input?: Uint8Array
  session?: number
  options?: string | null
  maxEdge?: number
  cancelled?: Int32Array
}

const port = parentPort!
const { createConverter } = await import(pathToFileURL(workerData).href)
const engine = await createConverter()
const sessions = new Map<number, ReturnType<typeof engine.createSession>>()
const codes = [
  "JXRC_OK",
  "JXRC_ERR_INVALID_ARG",
  "JXRC_ERR_CANCELLED",
  "JXRC_ERR_IO",
  "JXRC_ERR_CODEC",
  "JXRC_ERR_OOM",
  "JXRC_ERR_INTERNAL",
]

// Each message completes synchronously on this worker. Codec threads run inside Wasm.
function dispatch({ id, op, input, session, maxEdge, options, cancelled }: Request) {
  try {
    if (cancelled && Atomics.load(cancelled, 0))
      throw Object.assign(new Error("Cancelled"), { status: 2 })
    if (op === "destroy") {
      sessions.get(session!)?.close()
      sessions.delete(session!)
      return
    }
    if (op === "create") {
      sessions.set(id, engine.createSession(input))
      port.postMessage({ id, result: id })
      return
    }
    if (op === "inspect") {
      port.postMessage({ id, result: JSON.stringify(engine.inspect(input)) })
      return
    }
    const opts = options ? JSON.parse(options) : {}
    let result
    if (op === "preview") result = engine.preview(input, maxEdge)
    else if (session) {
      const source = sessions.get(session)
      result = op === "animation" ? source.convertAnimation(opts) : source.convert(opts)
    } else result = engine.convert(input, opts)
    const { data, info } = result
    port.postMessage({ id, result: { data, metaJson: JSON.stringify(info) } }, [data.buffer])
  } catch (error) {
    const err = error as Error & { status?: number }
    const code =
      codes[err.status ?? (err instanceof TypeError || err instanceof RangeError ? 1 : 6)]
    port.postMessage({ id, error: { code, message: err.message } })
  }
}
port.on("message", dispatch)
port.postMessage({ id: 0, result: { version: engine.version, abi: engine.abiVersion } })
