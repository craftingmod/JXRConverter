import createModule from "./jxrc.mjs"

// Emscripten wraps malloc/free and string helpers with JS Number offsets.
// User C exports take Number on wasm32 or BigInt (i64) on wasm64.
export async function createConverter() {
  if (typeof SharedArrayBuffer === "undefined" || globalThis.crossOriginIsolated === false) {
    throw new Error("JXRConverter needs shared memory. Enable COOP and COEP in the browser.")
  }
  let module = await createModule()
  function close() {
    if (!module) return
    module.PThread.terminateAllThreads()
    // A caller may retain the closed converter long after a large conversion.
    module = null
  }
  if (module._jxrc_c_abi_version() !== 1) {
    close()
    throw new Error("Unexpected JXRConverter C ABI")
  }
  const ptrSize = module._jxrc_wasm_pointer_size()
  if (ptrSize !== 4 && ptrSize !== 8) {
    close()
    throw new Error(`Unsupported Wasm pointer size: ${ptrSize}`)
  }
  const is64 = ptrSize === 8
  const ptr = value => (is64 ? BigInt(value) : value)
  const addPtr = (value, delta) => (is64 ? value + BigInt(delta) : value + delta)
  const readPtrs = (buffer, byteOffset, count) =>
    is64 ? new BigUint64Array(buffer, byteOffset, count) : new Uint32Array(buffer, byteOffset, count)
  const resultBytes = 4 * ptrSize
  const sessionOutBytes = 2 * ptrSize
  const zeroPtr = ptr(0)

  let rawModulePromise = null
  function getRawModule() {
    if (!rawModulePromise) {
      rawModulePromise = import("./jxrc_raw.mjs")
        .then(mod => mod.default())
        .then(raw => {
          if (raw._jxrc_raw_abi_version() !== 1) {
            throw new Error("Unexpected jxrc_raw C ABI")
          }
          return raw
        })
        .catch(err => {
          rawModulePromise = null
          throw err
        })
    }
    return rawModulePromise
  }

  async function tryRawInspect(input) {
    const raw = await getRawModule()
    const base = raw._malloc(2 * ptrSize + input.length)
    if (!base) throw Object.assign(new Error("Failed to allocate RAW Wasm input"), { status: 5 })
    try {
      raw.HEAPU8.set(input, base + 2 * ptrSize)
      const out = ptr(base)
      const status = raw._jxrc_raw_inspect(
        addPtr(out, 2 * ptrSize),
        ptr(input.length),
        out,
        addPtr(out, ptrSize),
      )
      const [meta, error] = readPtrs(raw.HEAPU8.buffer, base, 2)
      if (status) {
        const message = error ? raw.UTF8ToString(Number(error)) : "RAW inspection failed"
        if (error) raw._jxrc_raw_free(error)
        throw Object.assign(new Error(message), { status })
      }
      const info = JSON.parse(raw.UTF8ToString(Number(meta)))
      if (meta) raw._jxrc_raw_free(meta)
      return info
    } finally {
      raw._free(base)
    }
  }

  async function tryRawDecode(input, maxEdge, preferThumbnail) {
    const raw = await getRawModule()
    const headerBytes = 5 * ptrSize
    const base = raw._malloc(headerBytes + input.length)
    if (!base) throw Object.assign(new Error("Failed to allocate RAW Wasm input"), { status: 5 })
    try {
      raw.HEAPU8.set(input, base + headerBytes)
      const out = ptr(base)
      const inPtr = addPtr(out, headerBytes)
      if (preferThumbnail) {
        raw.HEAPU8.fill(0, base, base + 3 * ptrSize)
        const st = raw._jxrc_raw_thumbnail(
          inPtr,
          ptr(input.length),
          out,
          addPtr(out, ptrSize),
          addPtr(out, 2 * ptrSize),
        )
        const [data, size, error] = readPtrs(raw.HEAPU8.buffer, base, 3)
        if (!st && data && size) {
          const bytes = raw.HEAPU8.slice(Number(data), Number(data) + Number(size))
          raw._jxrc_raw_free(data)
          return bytes
        }
        if (error) raw._jxrc_raw_free(error)
      }
      raw.HEAPU8.fill(0, base, base + headerBytes)
      const st = raw._jxrc_raw_decode_pfm(
        inPtr,
        ptr(input.length),
        maxEdge >>> 0,
        out,
        addPtr(out, ptrSize),
        addPtr(out, 2 * ptrSize),
        addPtr(out, 3 * ptrSize),
        addPtr(out, 4 * ptrSize),
      )
      const [data, size, , , error] = readPtrs(raw.HEAPU8.buffer, base, 5)
      if (st || !data || !size) {
        const message = error ? raw.UTF8ToString(Number(error)) : "RAW decode failed"
        if (error) raw._jxrc_raw_free(error)
        throw Object.assign(new Error(message), { status: st || 3 })
      }
      const bytes = raw.HEAPU8.slice(Number(data), Number(data) + Number(size))
      raw._jxrc_raw_free(data)
      return bytes
    } finally {
      raw._free(base)
    }
  }

  function isMissingRawError(err) {
    return typeof err?.message === "string" && /RAW/i.test(err.message)
  }

  function run(input, options, call) {
    if (!module) throw new Error("Converter is closed")
    if (input !== null && (!(input instanceof Uint8Array) || !input.length)) {
      throw new TypeError("Input must be a non-empty Uint8Array")
    }
    const json = options === undefined ? null : new TextEncoder().encode(JSON.stringify(options) + "\0")
    const length = input?.length ?? 0
    const base = module._malloc(resultBytes + length + (json?.length ?? 0))
    if (!base) throw Object.assign(new Error("Failed to allocate Wasm input"), { status: 5 })
    const out = ptr(base)
    const bytes = base + resultBytes
    const opts = bytes + length
    module.HEAPU8.fill(0, base, bytes)
    try {
      if (input) module.HEAPU8.set(input, bytes)
      if (json) module.HEAPU8.set(json, opts)
      const status = call(ptr(bytes), ptr(length), ptr(opts), out)
      // Memory may have grown during decoding. Always read the current view.
      const heap = module.HEAPU8
      const [data, size, meta, error] = readPtrs(heap.buffer, base, 4)
      if (status) {
        const message = error ? module.UTF8ToString(Number(error)) : "JXRConverter error " + status
        throw Object.assign(new Error(message), { status })
      }
      const info = JSON.parse(module.UTF8ToString(Number(meta)))
      return data ? { data: heap.slice(Number(data), Number(data) + Number(size)), info } : info
    } finally {
      module._jxrc_free_result(out)
      module._free(base)
    }
  }

  return {
    version: module.UTF8ToString(Number(module._jxrc_c_version())),
    abiVersion: module._jxrc_c_abi_version(),
    createSession(input) {
      if (!module) throw new Error("Converter is closed")
      if (!(input instanceof Uint8Array) || !input.length) {
        throw new TypeError("Input must be a non-empty Uint8Array")
      }
      const base = module._malloc(sessionOutBytes + input.length)
      if (!base) throw Object.assign(new Error("Failed to allocate Wasm input"), { status: 5 })
      let handle
      try {
        module.HEAPU8.set(input, base + sessionOutBytes)
        const out = ptr(base)
        const status = module._jxrc_session_create_bytes(
          addPtr(out, sessionOutBytes),
          ptr(input.length),
          out,
          addPtr(out, ptrSize),
        )
        const [session, error] = readPtrs(module.HEAPU8.buffer, base, 2)
        if (status) {
          const message = error ? module.UTF8ToString(Number(error)) : "Failed to create session"
          if (error) module._free(Number(error))
          throw Object.assign(new Error(message), { status })
        }
        handle = session
      } finally {
        module._free(base)
      }
      function convert(options, animated) {
        if (!handle || !module) throw new Error("Session is closed")
        const fn = animated ? module._jxrc_session_convert_animation_bytes : module._jxrc_session_convert_bytes
        return run(null, options, (_, __, opts, out) => fn(handle, opts, zeroPtr, out))
      }
      return {
        convert: (options = {}) => convert(options, false),
        convertAnimation: (options = {}) => convert(options, true),
        close() {
          if (module && handle) module._jxrc_session_destroy(handle)
          handle = zeroPtr
        },
      }
    },
    inspect: input => {
      try {
        return run(input, undefined, (p, n, _, out) =>
          module._jxrc_inspect_bytes(p, n, addPtr(out, 2 * ptrSize), addPtr(out, 3 * ptrSize)))
      } catch (err) {
        if (!isMissingRawError(err)) throw err
        return tryRawInspect(input)
      }
    },
    preview(input, maxEdge = 384) {
      if (!Number.isInteger(maxEdge) || maxEdge < 1 || maxEdge > 0xffffffff) {
        throw new RangeError("Invalid preview size")
      }
      try {
        return run(input, undefined, (p, n, _, out) =>
          module._jxrc_preview_bytes(p, n, maxEdge, zeroPtr, out))
      } catch (err) {
        if (!isMissingRawError(err)) throw err
        return tryRawDecode(input, maxEdge, true).then(bytes =>
          run(bytes, undefined, (p, n, _, out) =>
            module._jxrc_preview_bytes(p, n, maxEdge, zeroPtr, out)))
      }
    },
    convert: (input, options = {}) => {
      try {
        return run(input, options, (p, n, opts, out) =>
          module._jxrc_convert_bytes(p, n, opts, zeroPtr, out))
      } catch (err) {
        if (!isMissingRawError(err)) throw err
        return tryRawDecode(input, options.maxEdge ?? 0, false).then(bytes =>
          run(bytes, options, (p, n, opts, out) =>
            module._jxrc_convert_bytes(p, n, opts, zeroPtr, out)))
      }
    },
    convertAnimation: (input, options = {}) => run(input, options, (p, n, opts, out) =>
      module._jxrc_wasm_animation(p, n, opts, out)),
    close,
  }
}
