# libjxl 0.12 retains full frames and Modular planes through entropy coding.
# Compile build-local copies so a shared dependency checkout stays pristine.
function(jxrc_jxl_source file)
    set(input "${libjxl_SOURCE_DIR}/lib/jxl/${file}.cc")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${input}")
    file(READ "${input}" source)
    set(index 1)
    while(index LESS ARGC)
        math(EXPR next "${index} + 1")
        string(REPLACE "${ARGV${index}}" "${ARGV${next}}" patched "${source}")
        if(patched STREQUAL source)
            message(FATAL_ERROR "Review libjxl memory patch for ${file}.cc")
        endif()
        set(source "${patched}")
        math(EXPR index "${index} + 2")
    endwhile()
    set(output "${CMAKE_CURRENT_BINARY_DIR}/jxrc_${file}.cc")
    file(CONFIGURE OUTPUT "${output}" CONTENT "${source}" @ONLY)
    get_target_property(sources jxl_enc-obj SOURCES)
    list(FILTER sources EXCLUDE REGEX "(^|/)jxl/${file}\\.cc$")
    set_property(TARGET jxl_enc-obj PROPERTY SOURCES "${sources};${output}")
endfunction()

# The global tree and token passes use only the prepared Modular streams.
jxrc_jxl_source(enc_frame "/*do_color=*/cparams.modular_mode));" [=[/*do_color=*/cparams.modular_mode));
    if (cparams.modular_mode && !enc_state.streaming_mode) {
      color = Image3F();
      extra_channels.clear();
    }]=])

# EncodeStream tests channel.empty() even after tokenization. Keep the
# descriptors, but release each worker's planes once its tokens are complete.
jxrc_jxl_source(enc_modular "tokens_[stream_id], &image_widths_[stream_id]));"
    [=[tokens_[stream_id], &image_widths_[stream_id]));
    for (auto& channel : stream_images_[stream_id].channel) {
      channel.plane = ImageI();
    }]=]
    [=[#include "modular/options.h"]=] [=[#include "lib/jxl/modular/options.h"]=])

# Preserve DFS order for candidate patches because it selects the border
# reference color. Once the component is too large to qualify, queue each
# remaining pixel just once (0 unseen, 2 queued, 1 visited).
jxrc_jxl_source(enc_patch_dictionary
    "queue.clear();" "decltype(queue)().swap(queue);"
    "if (visited_row[cur.second * visited_stride + cur.first]) continue;"
    "if (visited_row[cur.second * visited_stride + cur.first] == 1) continue;"
    "stack.push_back(next);" [=[auto& visit = visited_row[next.second * visited_stride + next.first];
              if (visit == 0) {
                if (max_x - min_x >= kMaxPatchSize ||
                    max_y - min_y >= kMaxPatchSize) {
                  visit = 2;
                }
                stack.push_back(next);
              }]=])
