import createModule from "./jxrc.mjs"

// Emscripten wraps malloc/free and string helpers with JS Number offsets.
// User C exports take i64 (BigInt). The heap is capped well below 2^53.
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

  function run(input, options, call) {
    if (!module) throw new Error("Converter is closed")
    if (input !== null && (!(input instanceof Uint8Array) || !input.length)) {
      throw new TypeError("Input must be a non-empty Uint8Array")
    }
    const json = options === undefined ? null : new TextEncoder().encode(JSON.stringify(options) + "\0")
    const length = input?.length ?? 0
    const base = module._malloc(32 + length + (json?.length ?? 0))
    if (!base) throw Object.assign(new Error("Failed to allocate Wasm input"), { status: 5 })
    const out = BigInt(base)
    const bytes = base + 32
    const opts = bytes + length
    module.HEAPU8.fill(0, base, bytes)
    try {
      if (input) module.HEAPU8.set(input, bytes)
      if (json) module.HEAPU8.set(json, opts)
      const status = call(BigInt(bytes), BigInt(length), BigInt(opts), out)
      // Memory may have grown during decoding. Always read the current view.
      const heap = module.HEAPU8
      const [data, size, meta, error] = new BigUint64Array(heap.buffer, base, 4)
      if (status) {
        const message = error ? module.UTF8ToString(Number(error)) : "JXRConverter error " + status
        throw Object.assign(new Error(message), { status })
      }
      const info = JSON.parse(module.UTF8ToString(Number(meta)))
      return data ? { data: heap.slice(Number(data), Number(data + size)), info } : info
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
      const base = module._malloc(16 + input.length)
      if (!base) throw Object.assign(new Error("Failed to allocate Wasm input"), { status: 5 })
      let handle
      try {
        module.HEAPU8.set(input, base + 16)
        const out = BigInt(base)
        const status = module._jxrc_session_create_bytes(out + 16n, BigInt(input.length), out, out + 8n)
        const [session, error] = new BigUint64Array(module.HEAPU8.buffer, base, 2)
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
        return run(null, options, (_, __, opts, out) => fn(handle, opts, 0n, out))
      }
      return {
        convert: (options = {}) => convert(options, false),
        convertAnimation: (options = {}) => convert(options, true),
        close() {
          if (module && handle) module._jxrc_session_destroy(handle)
          handle = 0n
        },
      }
    },
    inspect: input => run(input, undefined, (p, n, _, out) =>
      module._jxrc_inspect_bytes(p, n, out + 16n, out + 24n)),
    preview(input, maxEdge = 384) {
      if (!Number.isInteger(maxEdge) || maxEdge < 1 || maxEdge > 0xffffffff) {
        throw new RangeError("Invalid preview size")
      }
      return run(input, undefined, (p, n, _, out) =>
        module._jxrc_preview_bytes(p, n, maxEdge, 0n, out))
    },
    convert: (input, options = {}) => run(input, options, (p, n, opts, out) =>
      module._jxrc_convert_bytes(p, n, opts, 0n, out)),
    convertAnimation: (input, options = {}) => run(input, options, (p, n, opts, out) =>
      module._jxrc_wasm_animation(p, n, opts, out)),
    close,
  }
}
