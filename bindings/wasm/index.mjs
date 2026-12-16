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
    inspect: input => run(input, undefined, (p, n, _, out) =>
      module._jxrc_inspect_bytes(p, n, addPtr(out, 2 * ptrSize), addPtr(out, 3 * ptrSize))),
    preview(input, maxEdge = 384) {
      if (!Number.isInteger(maxEdge) || maxEdge < 1 || maxEdge > 0xffffffff) {
        throw new RangeError("Invalid preview size")
      }
      return run(input, undefined, (p, n, _, out) =>
        module._jxrc_preview_bytes(p, n, maxEdge, zeroPtr, out))
    },
    convert: (input, options = {}) => run(input, options, (p, n, opts, out) =>
      module._jxrc_convert_bytes(p, n, opts, zeroPtr, out)),
    convertAnimation: (input, options = {}) => run(input, options, (p, n, opts, out) =>
      module._jxrc_wasm_animation(p, n, opts, out)),
    close,
  }
}
