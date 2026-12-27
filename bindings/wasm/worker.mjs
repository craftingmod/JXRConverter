import { createConverter } from "./index.mjs"

let enginePromise = null
const sessions = new Map()
let nextSessionId = 1

function getEngine() {
  if (!enginePromise) {
    enginePromise = createConverter().catch(err => {
      enginePromise = null
      throw err
    })
  }
  return enginePromise
}

self.onmessage = async ({ data: req }) => {
  const { id, op, input, options, maxEdge, sessionId } = req
  try {
    if (op === "close") {
      for (const session of sessions.values()) session.close()
      sessions.clear()
      if (enginePromise) {
        const engine = await enginePromise
        engine.close()
        enginePromise = null
      }
      self.postMessage({ id, result: null })
      return
    }

    const engine = await getEngine()

    if (op === "init") {
      self.postMessage({ id, result: { version: engine.version, abiVersion: engine.abiVersion } })
      return
    }
    if (op === "inspect") {
      self.postMessage({ id, result: await engine.inspect(input) })
      return
    }
    if (op === "createSession") {
      const sid = nextSessionId++
      sessions.set(sid, engine.createSession(input))
      self.postMessage({ id, result: sid })
      return
    }
    if (op === "closeSession") {
      sessions.get(sessionId)?.close()
      sessions.delete(sessionId)
      self.postMessage({ id, result: null })
      return
    }

    let result
    if (op === "preview") {
      result = await engine.preview(input, maxEdge)
    } else if (sessionId !== undefined) {
      const session = sessions.get(sessionId)
      if (!session) throw new Error("Session is closed")
      result = op === "convertAnimation"
        ? session.convertAnimation(options)
        : session.convert(options)
    } else if (op === "convertAnimation") {
      result = engine.convertAnimation(input, options)
    } else {
      result = await engine.convert(input, options)
    }

    self.postMessage({ id, result }, [result.data.buffer])
  } catch (error) {
    const err = error instanceof Error ? error : new Error(String(error))
    const status = typeof error === "object" && error !== null && "status" in error
      ? error.status
      : undefined
    self.postMessage({ id, error: { message: err.message, status } })
  }
}
