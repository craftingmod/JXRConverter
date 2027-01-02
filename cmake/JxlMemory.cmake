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
# Also avoid allocating unused RGB planes and pre-Gaborish orig_opsin buffers,
# and release JPEG/VarDCT coefficient, color, linear, masking, and per-group AC
# token buffers as soon as later stages no longer read them.
jxrc_jxl_source(enc_frame
    "/*do_color=*/cparams.modular_mode));" [=[/*do_color=*/cparams.modular_mode));
    if (!enc_state.streaming_mode) {
      color = Image3F();
      extra_channels.clear();
    }]=]
    [=[  // Save pre-Gaborish opsin for AR control field heuristics computation.
  Image3F orig_opsin;
  JXL_ASSIGN_OR_RETURN(
      orig_opsin, Image3F::Create(memory_manager, rect.xsize(), rect.ysize()));
  JXL_RETURN_IF_ERROR(CopyImageTo(rect, *opsin, Rect(orig_opsin), &orig_opsin));
  JXL_RETURN_IF_ERROR(orig_opsin.ShrinkTo(enc_state->shared.frame_dim.xsize,
                                          enc_state->shared.frame_dim.ysize));

  JXL_RETURN_IF_ERROR(LossyFrameHeuristics(frame_header, enc_state, enc_modular,
                                           linear, opsin, rect, cms, pool,
                                           aux_out));

  JXL_RETURN_IF_ERROR(InitializePassesEncoder(
      frame_header, *opsin, rect, cms, pool, enc_state, enc_modular, aux_out));

  JXL_RETURN_IF_ERROR(
      ComputeARHeuristics(frame_header, enc_state, orig_opsin, rect, pool));]=]
    [=[  // Save pre-Gaborish opsin only when dynamic AR heuristics will inspect it.
  const bool need_orig_opsin =
      enc_state->cparams.butteraugli_distance >= kMinButteraugliForDynamicAR &&
      enc_state->cparams.speed_tier <= SpeedTier::kWombat &&
      frame_header.loop_filter.epf_iters > 0;
  Image3F orig_opsin;
  if (need_orig_opsin) {
    JXL_ASSIGN_OR_RETURN(
        orig_opsin, Image3F::Create(memory_manager, rect.xsize(), rect.ysize()));
    JXL_RETURN_IF_ERROR(
        CopyImageTo(rect, *opsin, Rect(orig_opsin), &orig_opsin));
    JXL_RETURN_IF_ERROR(orig_opsin.ShrinkTo(enc_state->shared.frame_dim.xsize,
                                            enc_state->shared.frame_dim.ysize));
  }

  JXL_RETURN_IF_ERROR(LossyFrameHeuristics(frame_header, enc_state, enc_modular,
                                           linear, opsin, rect, cms, pool,
                                           aux_out));
  if (!need_orig_opsin) {
    enc_state->initial_quant_masking1x1 = ImageF();
  }

  JXL_RETURN_IF_ERROR(InitializePassesEncoder(
      frame_header, *opsin, rect, cms, pool, enc_state, enc_modular, aux_out));
  *opsin = Image3F();

  JXL_RETURN_IF_ERROR(
      ComputeARHeuristics(frame_header, enc_state, orig_opsin, rect, pool));
  orig_opsin = Image3F();
  enc_state->initial_quant_masking1x1 = ImageF();]=]
    [=[      JXL_RETURN_IF_ERROR(ComputeVarDCTEncodingData(
          frame_header, linear, &color, group_rect, cms, pool, &enc_modular,
          &enc_state, aux_out));]=]
    [=[      JXL_RETURN_IF_ERROR(ComputeVarDCTEncodingData(
          frame_header, linear, &color, group_rect, cms, pool, &enc_modular,
          &enc_state, aux_out));
      linear_storage = Image3F();
      linear = nullptr;]=]
    [=[  // Allocating a large enough image avoids a copy when padding.
  JXL_ASSIGN_OR_RETURN(
      Image3F color,
      Image3F::Create(memory_manager, RoundUpToBlockDim(patch_rect.xsize()),
                      RoundUpToBlockDim(patch_rect.ysize())));
  JXL_RETURN_IF_ERROR(color.ShrinkTo(patch_rect.xsize(), patch_rect.ysize()));]=]
    [=[  // Allocating a large enough image avoids a copy when padding.
  Image3F color;
  if (!jpeg_data) {
    JXL_ASSIGN_OR_RETURN(
        color,
        Image3F::Create(memory_manager, RoundUpToBlockDim(patch_rect.xsize()),
                        RoundUpToBlockDim(patch_rect.ysize())));
    JXL_RETURN_IF_ERROR(color.ShrinkTo(patch_rect.xsize(), patch_rect.ysize()));
  }]=]
    "group_rect = Rect(color);"
    "group_rect = jpeg_data ? Rect(0, 0, patch_rect.xsize(), patch_rect.ysize()) : Rect(color);"
    [=[      JXL_RETURN_IF_ERROR(ComputeJPEGTranscodingData(
          *jpeg_data, frame_header, pool, &enc_modular, &enc_state));]=]
    [=[      JXL_RETURN_IF_ERROR(ComputeJPEGTranscodingData(
          *jpeg_data, frame_header, pool, &enc_modular, &enc_state));
      for (auto& comp : const_cast<jpeg::JPEGData*>(jpeg_data)->components) {
        std::vector<jpeg::coeff_t>().swap(comp.coeffs);
      }]=]
    [=[    JXL_RETURN_IF_ERROR(
        TokenizeAllCoefficients(frame_header, pool, &enc_state));]=]
    [=[    JXL_RETURN_IF_ERROR(
        TokenizeAllCoefficients(frame_header, pool, &enc_state));
    enc_state.coeffs.clear();]=]
    [=[      if (frame_header.encoding == FrameEncoding::kVarDCT) {
        JXL_RETURN_IF_ERROR(EncodeGroupTokenizedCoefficients(
            group_index, i, enc_state->histogram_idx[group_index], *enc_state,
            ac_group_code(i, group_index), my_aux_out));
      }]=]
    [=[      if (frame_header.encoding == FrameEncoding::kVarDCT) {
        JXL_RETURN_IF_ERROR(EncodeGroupTokenizedCoefficients(
            group_index, i, enc_state->histogram_idx[group_index], *enc_state,
            ac_group_code(i, group_index), my_aux_out));
        std::vector<Token>().swap(enc_state->passes[i].ac_tokens[group_index]);
      }]=]
    [=[      JXL_RETURN_IF_ERROR(enc_modular->EncodeStream(
          ac_group_code(i, group_index), my_aux_out, LayerType::ModularAcGroup,
          ModularStreamId::ModularAC(ac_group_id, i)));]=]
    [=[      JXL_RETURN_IF_ERROR(enc_modular->EncodeStream(
          ac_group_code(i, group_index), my_aux_out, LayerType::ModularAcGroup,
          ModularStreamId::ModularAC(ac_group_id, i)));
      JXL_RETURN_IF_ERROR(ac_group_code(i, group_index)->Shrink());]=])

# Avoid reserving worst-case AC token capacity for every DCT coefficient slot
# up front, and release unused vector capacity once a group is tokenized.
jxrc_jxl_source(enc_entropy_coder
    [=[#define HWY_TARGET_INCLUDE "lib/jxl/enc_entropy_coder.cc"]=]
    "#define HWY_TARGET_INCLUDE \"${CMAKE_CURRENT_BINARY_DIR}/jxrc_enc_entropy_coder.cc\""
    "output->reserve(3 * xsize_blocks * ysize_blocks * kDCTBlockSize);"
    "output->reserve(xsize_blocks * ysize_blocks * 16);"
    [=[        offset[c] += size;
      }
    }
  }
  return true;]=]
    [=[        offset[c] += size;
      }
    }
  }
  output->shrink_to_fit();
  return true;]=])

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
