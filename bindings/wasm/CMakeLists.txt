add_executable(jxrc_wasm engine.cpp)
target_link_libraries(jxrc_wasm PRIVATE jxrc)
set_target_properties(jxrc_wasm PROPERTIES OUTPUT_NAME jxrc SUFFIX ".mjs")
if(CMAKE_SIZEOF_VOID_P EQUAL 8)
    set(jxrc_wasm_max_memory 8GB)
else()
    set(jxrc_wasm_max_memory 4GB)
endif()
target_link_options(jxrc_wasm PRIVATE
    --no-entry
    -sMODULARIZE=1
    -sENVIRONMENT=web,worker,node
    -sALLOW_MEMORY_GROWTH=1
    -sINITIAL_MEMORY=64MB
    -sMAXIMUM_MEMORY=${jxrc_wasm_max_memory}
    -sSTACK_SIZE=4MB
    -sDEFAULT_PTHREAD_STACK_SIZE=2MB
    -sPTHREAD_POOL_SIZE=12
    -sPTHREAD_POOL_SIZE_STRICT=2
    -sEXPORTED_RUNTIME_METHODS=HEAPU8,UTF8ToString,PThread
    -sEXPORTED_FUNCTIONS=_malloc,_free,_jxrc_wasm_pointer_size,_jxrc_c_abi_version,_jxrc_c_version,_jxrc_inspect_bytes,_jxrc_preview_bytes,_jxrc_convert_bytes,_jxrc_free_result,_jxrc_session_create_bytes,_jxrc_session_convert_bytes,_jxrc_session_convert_animation_bytes,_jxrc_session_destroy)

add_executable(jxrc_raw_wasm
    raw_wasm.cpp
    "${PROJECT_SOURCE_DIR}/src/native/raw_still.cpp")
target_include_directories(jxrc_raw_wasm PRIVATE
    "${PROJECT_SOURCE_DIR}/include"
    "${PROJECT_SOURCE_DIR}/src/native"
    "${jpeg_SOURCE_DIR}/src"
    "${jpeg_BINARY_DIR}")
target_compile_definitions(jxrc_raw_wasm PRIVATE EHVIEWER_HDR_CODECS)
target_link_libraries(jxrc_raw_wasm PRIVATE jxrc_raw)
set_target_properties(jxrc_raw_wasm PROPERTIES OUTPUT_NAME jxrc_raw SUFFIX ".mjs")
target_link_options(jxrc_raw_wasm PRIVATE
    --no-entry
    -sMODULARIZE=1
    -sENVIRONMENT=web,worker,node
    -sALLOW_MEMORY_GROWTH=1
    -sINITIAL_MEMORY=32MB
    -sMAXIMUM_MEMORY=${jxrc_wasm_max_memory}
    -sSTACK_SIZE=4MB
    -sEXPORTED_RUNTIME_METHODS=HEAPU8,UTF8ToString
    -sEXPORTED_FUNCTIONS=_malloc,_free,_jxrc_raw_abi_version,_jxrc_raw_free,_jxrc_raw_inspect,_jxrc_raw_thumbnail,_jxrc_raw_decode_pfm)

configure_file(index.mjs index.mjs COPYONLY)
configure_file(index.d.ts index.d.ts COPYONLY)
configure_file(worker.mjs worker.mjs COPYONLY)
install(FILES index.mjs index.d.ts worker.mjs
    "${CMAKE_CURRENT_BINARY_DIR}/jxrc.mjs" "${CMAKE_CURRENT_BINARY_DIR}/jxrc.wasm"
    "${CMAKE_CURRENT_BINARY_DIR}/jxrc_raw.mjs" "${CMAKE_CURRENT_BINARY_DIR}/jxrc_raw.wasm"
    DESTINATION . COMPONENT Runtime)
