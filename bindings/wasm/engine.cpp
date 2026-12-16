#include "jxrc/jxrc_c.h"
#include <emscripten/emscripten.h>

static_assert(sizeof(void*) == 8 && sizeof(size_t) == 8, "Memory64 is required");
#if !defined(__wasm_simd128__) || !defined(__EMSCRIPTEN_PTHREADS__)
#error "JXRConverter requires SIMD128 and pthreads"
#endif

// The JS bridge reads these four wasm64 fields directly.
static_assert(sizeof(jxrc_buffer_result_t) == 32);
static_assert(offsetof(jxrc_buffer_result_t, data) == 0);
static_assert(offsetof(jxrc_buffer_result_t, size) == 8);
static_assert(offsetof(jxrc_buffer_result_t, meta_json) == 16);
static_assert(offsetof(jxrc_buffer_result_t, error) == 24);

extern "C" EMSCRIPTEN_KEEPALIVE jxrc_status_t jxrc_wasm_animation(
    const uint8_t* bytes, size_t size, const char* options, jxrc_buffer_result_t* out) {
    jxrc_session_t* session = nullptr;
    auto status = jxrc_session_create_bytes(bytes, size, &session, &out->error);
    if (status != JXRC_OK) return status;
    status = jxrc_session_convert_animation_bytes(session, options, nullptr, out);
    jxrc_session_destroy(session);
    return status;
}
