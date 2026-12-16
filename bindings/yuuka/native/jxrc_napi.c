#define NAPI_VERSION 8
#include <node_api.h>

#include "jxrc/jxrc_c.h"

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
# ifndef WIN32_LEAN_AND_MEAN
#  define WIN32_LEAN_AND_MEAN
# endif
# include <windows.h>
typedef HMODULE jxrc_lib_handle_t;
#else
# include <dlfcn.h>
typedef void* jxrc_lib_handle_t;
#endif

typedef struct {
    jxrc_lib_handle_t handle;
    uint32_t (*c_abi_version)(void);
    const char* (*c_version)(void);
    jxrc_cancel_token_t* (*cancel_token_create)(void);
    void (*cancel_token_cancel)(jxrc_cancel_token_t*);
    void (*cancel_token_destroy)(jxrc_cancel_token_t*);
    jxrc_status_t (*inspect_bytes)(const uint8_t*, size_t, char**, char**);
    jxrc_status_t (*preview_bytes)(const uint8_t*, size_t, unsigned, jxrc_cancel_token_t*, jxrc_buffer_result_t*);
    jxrc_status_t (*convert_bytes)(const uint8_t*, size_t, const char*, jxrc_cancel_token_t*, jxrc_buffer_result_t*);
    jxrc_status_t (*convert_file)(const char*, const char*, const char*, char**, char**);
    jxrc_status_t (*session_create_bytes)(const uint8_t*, size_t, jxrc_session_t**, char**);
    jxrc_status_t (*session_convert_bytes)(jxrc_session_t*, const char*, jxrc_cancel_token_t*, jxrc_buffer_result_t*);
    jxrc_status_t (*session_convert_animation_bytes)(jxrc_session_t*, const char*, jxrc_cancel_token_t*, jxrc_buffer_result_t*);
    void (*session_destroy)(jxrc_session_t*);
    void (*free_buffer)(uint8_t*);
    void (*free_string)(char*);
    void (*free_result)(jxrc_buffer_result_t*);
} jxrc_api_t;

static jxrc_api_t g_jxrc = {0};

static void* load_sym(jxrc_lib_handle_t h, const char* name) {
#ifdef _WIN32
    return (void*)GetProcAddress(h, name);
#else
    return dlsym(h, name);
#endif
}

static bool ensure_loaded(napi_env env) {
    if (g_jxrc.handle != NULL) return true;
    napi_throw_error(env, "JXRC_NOT_LOADED", "JXRConverter native library is not loaded; call loadLibrary(path) first");
    return false;
}

static const char* status_code_str(jxrc_status_t st) {
    switch (st) {
    case JXRC_ERR_INVALID_ARG: return "JXRC_ERR_INVALID_ARG";
    case JXRC_ERR_CANCELLED:   return "JXRC_ERR_CANCELLED";
    case JXRC_ERR_IO:          return "JXRC_ERR_IO";
    case JXRC_ERR_CODEC:       return "JXRC_ERR_CODEC";
    case JXRC_ERR_OOM:         return "JXRC_ERR_OOM";
    default:                   return "JXRC_ERR_INTERNAL";
    }
}

static napi_value make_error(napi_env env, jxrc_status_t st, const char* msg) {
    napi_value code_val, msg_val, err_val;
    napi_create_string_utf8(env, status_code_str(st), NAPI_AUTO_LENGTH, &code_val);
    napi_create_string_utf8(env, msg ? msg : "Unknown JXRConverter error", NAPI_AUTO_LENGTH, &msg_val);
    napi_create_error(env, code_val, msg_val, &err_val);
    return err_val;
}

static void free_external_buffer_cb(napi_env env, void* finalize_data, void* finalize_hint) {
    (void)env;
    (void)finalize_hint;
    if (finalize_data && g_jxrc.free_buffer) {
        g_jxrc.free_buffer((uint8_t*)finalize_data);
    }
}

static napi_value make_buffer_result_obj(napi_env env, jxrc_buffer_result_t* res) {
    napi_value obj, buf, meta;
    napi_create_object(env, &obj);

    if (res->size > 0 && res->data != NULL) {
        napi_status st = napi_create_external_buffer(env, res->size, res->data, free_external_buffer_cb, NULL, &buf);
        if (st == napi_ok) {
            res->data = NULL; /* ownership transferred to JS Buffer */
        } else {
            /* Some runtimes may disallow external buffers; fallback to copy */
            void* copy_ptr = NULL;
            napi_create_buffer_copy(env, res->size, res->data, &copy_ptr, &buf);
            g_jxrc.free_buffer(res->data);
            res->data = NULL;
        }
    } else {
        void* empty_ptr = NULL;
        napi_create_buffer(env, 0, &empty_ptr, &buf);
        if (res->data) {
            g_jxrc.free_buffer(res->data);
            res->data = NULL;
        }
    }
    res->size = 0;

    napi_create_string_utf8(env, res->meta_json ? res->meta_json : "{}", NAPI_AUTO_LENGTH, &meta);
    if (res->meta_json) {
        g_jxrc.free_string(res->meta_json);
        res->meta_json = NULL;
    }

    napi_set_named_property(env, obj, "data", buf);
    napi_set_named_property(env, obj, "metaJson", meta);
    return obj;
}

/* ---------------- Session & CancelToken wrappers ---------------- */

typedef struct {
    jxrc_session_t* ptr;
    bool in_flight;
} session_wrap_t;

typedef struct {
    jxrc_cancel_token_t* ptr;
} cancel_wrap_t;

static void session_finalizer(napi_env env, void* data, void* hint) {
    (void)env;
    (void)hint;
    session_wrap_t* w = (session_wrap_t*)data;
    if (w) {
        if (w->ptr && g_jxrc.session_destroy) {
            g_jxrc.session_destroy(w->ptr);
            w->ptr = NULL;
        }
        free(w);
    }
}

static void cancel_finalizer(napi_env env, void* data, void* hint) {
    (void)env;
    (void)hint;
    cancel_wrap_t* w = (cancel_wrap_t*)data;
    if (w) {
        if (w->ptr && g_jxrc.cancel_token_destroy) {
            g_jxrc.cancel_token_destroy(w->ptr);
            w->ptr = NULL;
        }
        free(w);
    }
}

static bool extract_uint8_array(napi_env env, napi_value val, const uint8_t** out_ptr, size_t* out_len) {
    bool is_ta = false;
    napi_is_typedarray(env, val, &is_ta);
    if (is_ta) {
        napi_typedarray_type type;
        size_t len = 0;
        void* data = NULL;
        if (napi_get_typedarray_info(env, val, &type, &len, &data, NULL, NULL) == napi_ok &&
            type == napi_uint8_array) {
            *out_ptr = (const uint8_t*)data;
            *out_len = len;
            return true;
        }
    }
    bool is_buf = false;
    napi_is_buffer(env, val, &is_buf);
    if (is_buf) {
        void* data = NULL;
        size_t len = 0;
        if (napi_get_buffer_info(env, val, &data, &len) == napi_ok) {
            *out_ptr = (const uint8_t*)data;
            *out_len = len;
            return true;
        }
    }
    napi_throw_type_error(env, "JXRC_ERR_INVALID_ARG", "Expected a Uint8Array or Buffer");
    return false;
}

static char* extract_optional_utf8(napi_env env, napi_value val) {
    napi_valuetype vt;
    napi_typeof(env, val, &vt);
    if (vt == napi_undefined || vt == napi_null) return NULL;
    if (vt != napi_string) {
        napi_throw_type_error(env, "JXRC_ERR_INVALID_ARG", "Expected optionsJson to be a string or null");
        return (char*)(intptr_t)-1;
    }
    size_t len = 0;
    napi_get_value_string_utf8(env, val, NULL, 0, &len);
    char* buf = (char*)malloc(len + 1);
    if (!buf) {
        napi_throw_error(env, "JXRC_ERR_OOM", "Out of memory");
        return (char*)(intptr_t)-1;
    }
    napi_get_value_string_utf8(env, val, buf, len + 1, &len);
    return buf;
}

static jxrc_cancel_token_t* extract_optional_cancel(napi_env env, napi_value val, napi_ref* out_ref) {
    *out_ref = NULL;
    napi_valuetype vt;
    napi_typeof(env, val, &vt);
    if (vt == napi_undefined || vt == napi_null) return NULL;
    cancel_wrap_t* w = NULL;
    if (napi_get_value_external(env, val, (void**)&w) != napi_ok || !w || !w->ptr) {
        napi_throw_type_error(env, "JXRC_ERR_INVALID_ARG", "Invalid cancel token");
        return (jxrc_cancel_token_t*)(intptr_t)-1;
    }
    napi_create_reference(env, val, 1, out_ref);
    return w->ptr;
}

/* ---------------- loadLibrary / version ---------------- */

static napi_value fn_load_library(napi_env env, napi_callback_info info) {
    size_t argc = 1;
    napi_value argv[1];
    napi_get_cb_info(env, info, &argc, argv, NULL, NULL);
    if (argc < 1) {
        napi_throw_type_error(env, "JXRC_ERR_INVALID_ARG", "loadLibrary(path) requires a string path");
        return NULL;
    }

    if (g_jxrc.handle != NULL) {
        napi_value undef;
        napi_get_undefined(env, &undef);
        return undef;
    }

    jxrc_lib_handle_t h = NULL;
#ifdef _WIN32
    size_t wlen = 0;
    if (napi_get_value_string_utf16(env, argv[0], NULL, 0, &wlen) != napi_ok) {
        napi_throw_type_error(env, "JXRC_ERR_INVALID_ARG", "Expected library path string");
        return NULL;
    }
    wchar_t* wpath = (wchar_t*)malloc((wlen + 1) * sizeof(wchar_t));
    if (!wpath) {
        napi_throw_error(env, "JXRC_ERR_OOM", "Out of memory");
        return NULL;
    }
    napi_get_value_string_utf16(env, argv[0], (char16_t*)wpath, wlen + 1, &wlen);
    h = LoadLibraryExW(wpath, NULL, LOAD_WITH_ALTERED_SEARCH_PATH);
    if (!h) {
        DWORD err = GetLastError();
        char msg[256];
        snprintf(msg, sizeof(msg), "LoadLibraryExW failed with error %lu", (unsigned long)err);
        free(wpath);
        napi_throw_error(env, "JXRC_LOAD_FAILED", msg);
        return NULL;
    }
    free(wpath);
#else
    size_t len = 0;
    if (napi_get_value_string_utf8(env, argv[0], NULL, 0, &len) != napi_ok) {
        napi_throw_type_error(env, "JXRC_ERR_INVALID_ARG", "Expected library path string");
        return NULL;
    }
    char* path = (char*)malloc(len + 1);
    if (!path) {
        napi_throw_error(env, "JXRC_ERR_OOM", "Out of memory");
        return NULL;
    }
    napi_get_value_string_utf8(env, argv[0], path, len + 1, &len);
    h = dlopen(path, RTLD_LOCAL | RTLD_NOW);
    if (!h) {
        const char* dlerr = dlerror();
        free(path);
        napi_throw_error(env, "JXRC_LOAD_FAILED", dlerr ? dlerr : "dlopen failed");
        return NULL;
    }
    free(path);
#endif

    jxrc_api_t api = {0};
    api.handle = h;
    #define LOAD_REQ(field, sym) \
        api.field = load_sym(h, sym); \
        if (!api.field) { \
            napi_throw_error(env, "JXRC_SYMBOL_MISSING", "Missing symbol: " sym); \
            return NULL; \
        }

    LOAD_REQ(c_abi_version, "jxrc_c_abi_version");
    LOAD_REQ(c_version, "jxrc_c_version");
    LOAD_REQ(cancel_token_create, "jxrc_cancel_token_create");
    LOAD_REQ(cancel_token_cancel, "jxrc_cancel_token_cancel");
    LOAD_REQ(cancel_token_destroy, "jxrc_cancel_token_destroy");
    LOAD_REQ(inspect_bytes, "jxrc_inspect_bytes");
    LOAD_REQ(preview_bytes, "jxrc_preview_bytes");
    LOAD_REQ(convert_bytes, "jxrc_convert_bytes");
    LOAD_REQ(convert_file, "jxrc_convert_file");
    LOAD_REQ(session_create_bytes, "jxrc_session_create_bytes");
    LOAD_REQ(session_convert_bytes, "jxrc_session_convert_bytes");
    LOAD_REQ(session_convert_animation_bytes, "jxrc_session_convert_animation_bytes");
    LOAD_REQ(session_destroy, "jxrc_session_destroy");
    LOAD_REQ(free_buffer, "jxrc_free_buffer");
    LOAD_REQ(free_string, "jxrc_free_string");
    LOAD_REQ(free_result, "jxrc_free_result");
    #undef LOAD_REQ

    uint32_t abi = api.c_abi_version();
    if (abi != JXRC_C_ABI_VERSION) {
        char msg[128];
        snprintf(msg, sizeof(msg), "Incompatible jxrc C ABI version: expected %u, got %u", JXRC_C_ABI_VERSION, abi);
        napi_throw_error(env, "JXRC_ABI_MISMATCH", msg);
        return NULL;
    }

    g_jxrc = api;
    napi_value undef;
    napi_get_undefined(env, &undef);
    return undef;
}

static napi_value fn_version(napi_env env, napi_callback_info info) {
    (void)info;
    if (!ensure_loaded(env)) return NULL;
    napi_value out;
    napi_create_string_utf8(env, g_jxrc.c_version(), NAPI_AUTO_LENGTH, &out);
    return out;
}

static napi_value fn_abi_version(napi_env env, napi_callback_info info) {
    (void)info;
    if (!ensure_loaded(env)) return NULL;
    napi_value out;
    napi_create_uint32(env, g_jxrc.c_abi_version(), &out);
    return out;
}

static napi_value fn_create_cancel_token(napi_env env, napi_callback_info info) {
    (void)info;
    if (!ensure_loaded(env)) return NULL;
    jxrc_cancel_token_t* tok = g_jxrc.cancel_token_create();
    if (!tok) {
        napi_throw_error(env, "JXRC_ERR_OOM", "Cannot allocate cancel token");
        return NULL;
    }
    cancel_wrap_t* w = (cancel_wrap_t*)calloc(1, sizeof(cancel_wrap_t));
    if (!w) {
        g_jxrc.cancel_token_destroy(tok);
        napi_throw_error(env, "JXRC_ERR_OOM", "Out of memory");
        return NULL;
    }
    w->ptr = tok;
    napi_value ext;
    napi_create_external(env, w, cancel_finalizer, NULL, &ext);
    return ext;
}

static napi_value fn_cancel_token(napi_env env, napi_callback_info info) {
    if (!ensure_loaded(env)) return NULL;
    size_t argc = 1;
    napi_value argv[1];
    napi_get_cb_info(env, info, &argc, argv, NULL, NULL);
    if (argc < 1) return NULL;
    cancel_wrap_t* w = NULL;
    if (napi_get_value_external(env, argv[0], (void**)&w) == napi_ok && w && w->ptr) {
        g_jxrc.cancel_token_cancel(w->ptr);
    }
    napi_value undef;
    napi_get_undefined(env, &undef);
    return undef;
}

/* ---------------- Async Worker ---------------- */

typedef enum {
    JOB_INSPECT = 0,
    JOB_PREVIEW = 1,
    JOB_CONVERT = 2,
    JOB_SESSION_CREATE = 3,
    JOB_SESSION_CONVERT = 4,
    JOB_SESSION_CONVERT_ANIM = 5,
    JOB_CONVERT_FILE = 6
} job_kind_t;

typedef struct {
    job_kind_t kind;
    napi_async_work work;
    napi_deferred deferred;

    napi_ref input_ref;
    const uint8_t* input_ptr;
    size_t input_len;

    napi_ref session_ref;
    session_wrap_t* session_wrap;

    napi_ref cancel_ref;
    jxrc_cancel_token_t* cancel_ptr;

    char* options_json;
    char* input_path;
    char* output_path;
    unsigned max_edge;

    jxrc_status_t status;
    char* info_json;
    char* error;
    jxrc_session_t* new_session;
    jxrc_buffer_result_t buf_res;
} async_job_t;

static void job_execute(napi_env env, void* data) {
    (void)env;
    async_job_t* j = (async_job_t*)data;
    switch (j->kind) {
    case JOB_INSPECT:
        j->status = g_jxrc.inspect_bytes(j->input_ptr, j->input_len, &j->info_json, &j->error);
        break;
    case JOB_PREVIEW:
        j->status = g_jxrc.preview_bytes(j->input_ptr, j->input_len, j->max_edge, j->cancel_ptr, &j->buf_res);
        break;
    case JOB_CONVERT:
        j->status = g_jxrc.convert_bytes(j->input_ptr, j->input_len, j->options_json, j->cancel_ptr, &j->buf_res);
        break;
    case JOB_SESSION_CREATE:
        j->status = g_jxrc.session_create_bytes(j->input_ptr, j->input_len, &j->new_session, &j->error);
        break;
    case JOB_SESSION_CONVERT:
        j->status = g_jxrc.session_convert_bytes(j->session_wrap->ptr, j->options_json, j->cancel_ptr, &j->buf_res);
        break;
    case JOB_SESSION_CONVERT_ANIM:
        j->status = g_jxrc.session_convert_animation_bytes(j->session_wrap->ptr, j->options_json, j->cancel_ptr, &j->buf_res);
        break;
    case JOB_CONVERT_FILE:
        j->status = g_jxrc.convert_file(j->input_path, j->output_path, j->options_json, &j->info_json, &j->error);
        break;
    }
}

static void job_complete(napi_env env, napi_status status, void* data) {
    (void)status;
    async_job_t* j = (async_job_t*)data;

    if (j->session_wrap) j->session_wrap->in_flight = false;
    if (j->input_ref) napi_delete_reference(env, j->input_ref);
    if (j->session_ref) napi_delete_reference(env, j->session_ref);
    if (j->cancel_ref) napi_delete_reference(env, j->cancel_ref);
    free(j->options_json);
    free(j->input_path);
    free(j->output_path);

    if (j->status != JXRC_OK) {
        const char* err_msg = j->error ? j->error : j->buf_res.error;
        napi_reject_deferred(env, j->deferred, make_error(env, j->status, err_msg));
        if (j->error) g_jxrc.free_string(j->error);
        g_jxrc.free_result(&j->buf_res);
        if (j->new_session) g_jxrc.session_destroy(j->new_session);
    } else if (j->kind == JOB_INSPECT || j->kind == JOB_CONVERT_FILE) {
        napi_value str;
        napi_create_string_utf8(env, j->info_json ? j->info_json : "{}", NAPI_AUTO_LENGTH, &str);
        if (j->info_json) g_jxrc.free_string(j->info_json);
        napi_resolve_deferred(env, j->deferred, str);
    } else if (j->kind == JOB_SESSION_CREATE) {
        session_wrap_t* sw = (session_wrap_t*)calloc(1, sizeof(session_wrap_t));
        if (!sw) {
            g_jxrc.session_destroy(j->new_session);
            napi_reject_deferred(env, j->deferred, make_error(env, JXRC_ERR_OOM, "Out of memory"));
        } else {
            sw->ptr = j->new_session;
            napi_value ext;
            napi_create_external(env, sw, session_finalizer, NULL, &ext);
            napi_resolve_deferred(env, j->deferred, ext);
        }
    } else {
        napi_value obj = make_buffer_result_obj(env, &j->buf_res);
        napi_resolve_deferred(env, j->deferred, obj);
    }

    napi_delete_async_work(env, j->work);
    free(j);
}

static napi_value queue_job(napi_env env, async_job_t* j, const char* name) {
    napi_value promise, work_name;
    napi_create_promise(env, &j->deferred, &promise);
    napi_create_string_utf8(env, name, NAPI_AUTO_LENGTH, &work_name);
    napi_create_async_work(env, NULL, work_name, job_execute, job_complete, j, &j->work);
    napi_queue_async_work(env, j->work);
    return promise;
}

static napi_value fn_inspect_bytes(napi_env env, napi_callback_info info) {
    if (!ensure_loaded(env)) return NULL;
    size_t argc = 1;
    napi_value argv[1];
    napi_get_cb_info(env, info, &argc, argv, NULL, NULL);
    if (argc < 1) {
        napi_throw_type_error(env, "JXRC_ERR_INVALID_ARG", "inspectBytes(input) requires a Uint8Array");
        return NULL;
    }
    const uint8_t* ptr = NULL;
    size_t len = 0;
    if (!extract_uint8_array(env, argv[0], &ptr, &len)) return NULL;

    async_job_t* j = (async_job_t*)calloc(1, sizeof(async_job_t));
    if (!j) { napi_throw_error(env, "JXRC_ERR_OOM", "Out of memory"); return NULL; }
    j->kind = JOB_INSPECT;
    j->input_ptr = ptr;
    j->input_len = len;
    napi_create_reference(env, argv[0], 1, &j->input_ref);
    return queue_job(env, j, "jxrc:inspectBytes");
}

static napi_value fn_preview_bytes(napi_env env, napi_callback_info info) {
    if (!ensure_loaded(env)) return NULL;
    size_t argc = 3;
    napi_value argv[3];
    napi_get_cb_info(env, info, &argc, argv, NULL, NULL);
    if (argc < 1) {
        napi_throw_type_error(env, "JXRC_ERR_INVALID_ARG", "previewBytes(input, maxEdge, cancelToken?) requires input");
        return NULL;
    }
    const uint8_t* ptr = NULL;
    size_t len = 0;
    if (!extract_uint8_array(env, argv[0], &ptr, &len)) return NULL;

    uint32_t max_edge = 384;
    if (argc >= 2) {
        napi_valuetype vt;
        napi_typeof(env, argv[1], &vt);
        if (vt != napi_undefined && vt != napi_null) {
            if (napi_get_value_uint32(env, argv[1], &max_edge) != napi_ok) {
                napi_throw_type_error(env, "JXRC_ERR_INVALID_ARG", "maxEdge must be an unsigned integer");
                return NULL;
            }
        }
    }

    napi_ref cancel_ref = NULL;
    jxrc_cancel_token_t* cancel_ptr = NULL;
    if (argc >= 3) {
        cancel_ptr = extract_optional_cancel(env, argv[2], &cancel_ref);
        if (cancel_ptr == (jxrc_cancel_token_t*)(intptr_t)-1) return NULL;
    }

    async_job_t* j = (async_job_t*)calloc(1, sizeof(async_job_t));
    if (!j) {
        if (cancel_ref) napi_delete_reference(env, cancel_ref);
        napi_throw_error(env, "JXRC_ERR_OOM", "Out of memory");
        return NULL;
    }
    j->kind = JOB_PREVIEW;
    j->input_ptr = ptr;
    j->input_len = len;
    j->max_edge = max_edge;
    j->cancel_ptr = cancel_ptr;
    j->cancel_ref = cancel_ref;
    napi_create_reference(env, argv[0], 1, &j->input_ref);
    return queue_job(env, j, "jxrc:previewBytes");
}

static napi_value fn_convert_bytes(napi_env env, napi_callback_info info) {
    if (!ensure_loaded(env)) return NULL;
    size_t argc = 3;
    napi_value argv[3];
    napi_get_cb_info(env, info, &argc, argv, NULL, NULL);
    if (argc < 1) {
        napi_throw_type_error(env, "JXRC_ERR_INVALID_ARG", "convertBytes(input, optionsJson?, cancelToken?) requires input");
        return NULL;
    }
    const uint8_t* ptr = NULL;
    size_t len = 0;
    if (!extract_uint8_array(env, argv[0], &ptr, &len)) return NULL;

    char* opts_json = NULL;
    if (argc >= 2) {
        opts_json = extract_optional_utf8(env, argv[1]);
        if (opts_json == (char*)(intptr_t)-1) return NULL;
    }

    napi_ref cancel_ref = NULL;
    jxrc_cancel_token_t* cancel_ptr = NULL;
    if (argc >= 3) {
        cancel_ptr = extract_optional_cancel(env, argv[2], &cancel_ref);
        if (cancel_ptr == (jxrc_cancel_token_t*)(intptr_t)-1) {
            free(opts_json);
            return NULL;
        }
    }

    async_job_t* j = (async_job_t*)calloc(1, sizeof(async_job_t));
    if (!j) {
        free(opts_json);
        if (cancel_ref) napi_delete_reference(env, cancel_ref);
        napi_throw_error(env, "JXRC_ERR_OOM", "Out of memory");
        return NULL;
    }
    j->kind = JOB_CONVERT;
    j->input_ptr = ptr;
    j->input_len = len;
    j->options_json = opts_json;
    j->cancel_ptr = cancel_ptr;
    j->cancel_ref = cancel_ref;
    napi_create_reference(env, argv[0], 1, &j->input_ref);
    return queue_job(env, j, "jxrc:convertBytes");
}

static napi_value fn_session_create_bytes(napi_env env, napi_callback_info info) {
    if (!ensure_loaded(env)) return NULL;
    size_t argc = 1;
    napi_value argv[1];
    napi_get_cb_info(env, info, &argc, argv, NULL, NULL);
    if (argc < 1) {
        napi_throw_type_error(env, "JXRC_ERR_INVALID_ARG", "sessionCreateBytes(input) requires input");
        return NULL;
    }
    const uint8_t* ptr = NULL;
    size_t len = 0;
    if (!extract_uint8_array(env, argv[0], &ptr, &len)) return NULL;

    async_job_t* j = (async_job_t*)calloc(1, sizeof(async_job_t));
    if (!j) { napi_throw_error(env, "JXRC_ERR_OOM", "Out of memory"); return NULL; }
    j->kind = JOB_SESSION_CREATE;
    j->input_ptr = ptr;
    j->input_len = len;
    napi_create_reference(env, argv[0], 1, &j->input_ref);
    return queue_job(env, j, "jxrc:sessionCreateBytes");
}

static napi_value fn_session_convert_common(napi_env env, napi_callback_info info, job_kind_t kind, const char* work_name) {
    if (!ensure_loaded(env)) return NULL;
    size_t argc = 3;
    napi_value argv[3];
    napi_get_cb_info(env, info, &argc, argv, NULL, NULL);
    if (argc < 1) {
        napi_throw_type_error(env, "JXRC_ERR_INVALID_ARG", "Session handle is required");
        return NULL;
    }
    session_wrap_t* sw = NULL;
    if (napi_get_value_external(env, argv[0], (void**)&sw) != napi_ok || !sw || !sw->ptr) {
        napi_throw_error(env, "JXRC_SESSION_CLOSED", "ConversionSession is closed");
        return NULL;
    }
    if (sw->in_flight) {
        napi_throw_error(env, "JXRC_SESSION_BUSY", "ConversionSession does not allow concurrent operations");
        return NULL;
    }

    char* opts_json = NULL;
    if (argc >= 2) {
        opts_json = extract_optional_utf8(env, argv[1]);
        if (opts_json == (char*)(intptr_t)-1) return NULL;
    }

    napi_ref cancel_ref = NULL;
    jxrc_cancel_token_t* cancel_ptr = NULL;
    if (argc >= 3) {
        cancel_ptr = extract_optional_cancel(env, argv[2], &cancel_ref);
        if (cancel_ptr == (jxrc_cancel_token_t*)(intptr_t)-1) {
            free(opts_json);
            return NULL;
        }
    }

    async_job_t* j = (async_job_t*)calloc(1, sizeof(async_job_t));
    if (!j) {
        free(opts_json);
        if (cancel_ref) napi_delete_reference(env, cancel_ref);
        napi_throw_error(env, "JXRC_ERR_OOM", "Out of memory");
        return NULL;
    }
    sw->in_flight = true;
    j->kind = kind;
    j->session_wrap = sw;
    j->options_json = opts_json;
    j->cancel_ptr = cancel_ptr;
    j->cancel_ref = cancel_ref;
    napi_create_reference(env, argv[0], 1, &j->session_ref);
    return queue_job(env, j, work_name);
}

static napi_value fn_session_convert_bytes(napi_env env, napi_callback_info info) {
    return fn_session_convert_common(env, info, JOB_SESSION_CONVERT, "jxrc:sessionConvertBytes");
}

static napi_value fn_session_convert_animation_bytes(napi_env env, napi_callback_info info) {
    return fn_session_convert_common(env, info, JOB_SESSION_CONVERT_ANIM, "jxrc:sessionConvertAnimationBytes");
}

static napi_value fn_session_destroy(napi_env env, napi_callback_info info) {
    size_t argc = 1;
    napi_value argv[1];
    napi_get_cb_info(env, info, &argc, argv, NULL, NULL);
    if (argc >= 1) {
        session_wrap_t* sw = NULL;
        if (napi_get_value_external(env, argv[0], (void**)&sw) == napi_ok && sw) {
            if (sw->in_flight) {
                napi_throw_error(env, "JXRC_SESSION_BUSY", "Cannot close ConversionSession while an operation is in flight");
                return NULL;
            }
            if (sw->ptr && g_jxrc.session_destroy) {
                g_jxrc.session_destroy(sw->ptr);
                sw->ptr = NULL;
            }
        }
    }
    napi_value undef;
    napi_get_undefined(env, &undef);
    return undef;
}

static napi_value fn_convert_file(napi_env env, napi_callback_info info) {
    if (!ensure_loaded(env)) return NULL;
    size_t argc = 3;
    napi_value argv[3];
    napi_get_cb_info(env, info, &argc, argv, NULL, NULL);
    if (argc < 2) {
        napi_throw_type_error(env, "JXRC_ERR_INVALID_ARG", "convertFile(inputPath, outputPath, optionsJson?) requires inputPath and outputPath");
        return NULL;
    }
    char* in_path = extract_optional_utf8(env, argv[0]);
    if (in_path == (char*)(intptr_t)-1) return NULL;
    if (!in_path) {
        napi_throw_type_error(env, "JXRC_ERR_INVALID_ARG", "inputPath must be a string");
        return NULL;
    }
    char* out_path = extract_optional_utf8(env, argv[1]);
    if (out_path == (char*)(intptr_t)-1) { free(in_path); return NULL; }
    if (!out_path) {
        free(in_path);
        napi_throw_type_error(env, "JXRC_ERR_INVALID_ARG", "outputPath must be a string");
        return NULL;
    }
    char* opts_json = NULL;
    if (argc >= 3) {
        opts_json = extract_optional_utf8(env, argv[2]);
        if (opts_json == (char*)(intptr_t)-1) {
            free(in_path);
            free(out_path);
            return NULL;
        }
    }

    async_job_t* j = (async_job_t*)calloc(1, sizeof(async_job_t));
    if (!j) {
        free(in_path);
        free(out_path);
        free(opts_json);
        napi_throw_error(env, "JXRC_ERR_OOM", "Out of memory");
        return NULL;
    }
    j->kind = JOB_CONVERT_FILE;
    j->input_path = in_path;
    j->output_path = out_path;
    j->options_json = opts_json;
    return queue_job(env, j, "jxrc:convertFile");
}

static napi_value init_module(napi_env env, napi_value exports) {
    const napi_property_descriptor props[] = {
        {"loadLibrary", NULL, fn_load_library, NULL, NULL, NULL, napi_default, NULL},
        {"version", NULL, fn_version, NULL, NULL, NULL, napi_default, NULL},
        {"abiVersion", NULL, fn_abi_version, NULL, NULL, NULL, napi_default, NULL},
        {"createCancelToken", NULL, fn_create_cancel_token, NULL, NULL, NULL, napi_default, NULL},
        {"cancelToken", NULL, fn_cancel_token, NULL, NULL, NULL, napi_default, NULL},
        {"inspectBytes", NULL, fn_inspect_bytes, NULL, NULL, NULL, napi_default, NULL},
        {"previewBytes", NULL, fn_preview_bytes, NULL, NULL, NULL, napi_default, NULL},
        {"convertBytes", NULL, fn_convert_bytes, NULL, NULL, NULL, napi_default, NULL},
        {"convertFile", NULL, fn_convert_file, NULL, NULL, NULL, napi_default, NULL},
        {"sessionCreateBytes", NULL, fn_session_create_bytes, NULL, NULL, NULL, napi_default, NULL},
        {"sessionConvertBytes", NULL, fn_session_convert_bytes, NULL, NULL, NULL, napi_default, NULL},
        {"sessionConvertAnimationBytes", NULL, fn_session_convert_animation_bytes, NULL, NULL, NULL, napi_default, NULL},
        {"sessionDestroy", NULL, fn_session_destroy, NULL, NULL, NULL, napi_default, NULL},
    };
    napi_define_properties(env, exports, sizeof(props) / sizeof(props[0]), props);
    return exports;
}

NAPI_MODULE(NODE_GYP_MODULE_NAME, init_module)
