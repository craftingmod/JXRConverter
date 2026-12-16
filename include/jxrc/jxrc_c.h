#pragma once

#include <stddef.h>
#include <stdint.h>

#if defined(_WIN32) && !defined(JXRC_STATIC)
# if defined(JXRC_BUILDING_LIBRARY)
#  define JXRC_C_EXPORT __declspec(dllexport)
# else
#  define JXRC_C_EXPORT __declspec(dllimport)
# endif
#elif defined(__GNUC__) || defined(__clang__)
# define JXRC_C_EXPORT __attribute__((visibility("default")))
#else
# define JXRC_C_EXPORT
#endif

#ifdef __cplusplus
extern "C" {
#endif

#define JXRC_C_ABI_VERSION 1u

typedef enum {
    JXRC_OK = 0,
    JXRC_ERR_INVALID_ARG = 1,
    JXRC_ERR_CANCELLED = 2,
    JXRC_ERR_IO = 3,
    JXRC_ERR_CODEC = 4,
    JXRC_ERR_OOM = 5,
    JXRC_ERR_INTERNAL = 6
} jxrc_status_t;

typedef struct jxrc_session jxrc_session_t;
typedef struct jxrc_cancel_token jxrc_cancel_token_t;

typedef struct {
    uint8_t* data;
    size_t   size;
    char*    meta_json;
    char*    error;
} jxrc_buffer_result_t;

JXRC_C_EXPORT uint32_t jxrc_c_abi_version(void);
JXRC_C_EXPORT const char* jxrc_c_version(void);

JXRC_C_EXPORT jxrc_cancel_token_t* jxrc_cancel_token_create(void);
JXRC_C_EXPORT void jxrc_cancel_token_cancel(jxrc_cancel_token_t* token);
JXRC_C_EXPORT void jxrc_cancel_token_destroy(jxrc_cancel_token_t* token);

JXRC_C_EXPORT jxrc_status_t jxrc_inspect_bytes(
    const uint8_t* input, size_t input_size,
    char** out_info_json, char** out_error);

JXRC_C_EXPORT jxrc_status_t jxrc_preview_bytes(
    const uint8_t* input, size_t input_size, unsigned max_edge,
    jxrc_cancel_token_t* cancel, jxrc_buffer_result_t* out);

JXRC_C_EXPORT jxrc_status_t jxrc_convert_bytes(
    const uint8_t* input, size_t input_size,
    const char* options_json,
    jxrc_cancel_token_t* cancel,
    jxrc_buffer_result_t* out);

JXRC_C_EXPORT jxrc_status_t jxrc_convert_file(
    const char* input_path, const char* output_path,
    const char* options_json,
    char** out_meta_json, char** out_error);

JXRC_C_EXPORT jxrc_status_t jxrc_session_create_bytes(
    const uint8_t* input, size_t input_size,
    jxrc_session_t** out_session, char** out_error);

JXRC_C_EXPORT jxrc_status_t jxrc_session_convert_bytes(
    jxrc_session_t* session, const char* options_json,
    jxrc_cancel_token_t* cancel, jxrc_buffer_result_t* out);

JXRC_C_EXPORT jxrc_status_t jxrc_session_convert_animation_bytes(
    jxrc_session_t* session, const char* options_json,
    jxrc_cancel_token_t* cancel, jxrc_buffer_result_t* out);

JXRC_C_EXPORT void jxrc_session_destroy(jxrc_session_t* session);

JXRC_C_EXPORT void jxrc_free_buffer(uint8_t* data);
JXRC_C_EXPORT void jxrc_free_string(char* str);
JXRC_C_EXPORT void jxrc_free_result(jxrc_buffer_result_t* res);

#ifdef __cplusplus
}
#endif
