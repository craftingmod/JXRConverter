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
      JXL_RETURN_IF_ERROR(ac_group_code(i, group_index)->Shrink());]=]
    [=[  if (p->progressive_mode == Override::kOn ||
      p->qprogressive_mode == Override::kOn) {
    p->responsive = 1;]=]
    [=[  if (p->progressive_mode == Override::kOn ||
      p->qprogressive_mode == Override::kOn) {
    if (p->modular_mode || p->responsive != 0) {
      p->responsive = 1;
    }]=]
    [=[  if (cparams.progressive_dc != 0 || frame_info.dc_level != 0) {
    return false;
  }
  if (cparams.custom_progressive_mode ||
      cparams.qprogressive_mode == Override::kOn ||
      cparams.progressive_mode == Override::kOn) {
    return false;
  }]=]
    [=[  if (frame_info.dc_level != 0 || cparams.custom_progressive_mode) {
    return false;
  }
  const bool has_prog_dc = cparams.progressive_dc != 0;
  const bool has_prog_ac = cparams.qprogressive_mode == Override::kOn ||
                           cparams.progressive_mode == Override::kOn;
  if (has_prog_dc || has_prog_ac) {
    if (cparams.output_mode != 0 || cparams.modular_mode) {
      return false;
    }
    if (has_prog_dc && metadata.m.num_extra_channels > 0) {
      return false;
    }
    if (has_prog_dc) {
      if (cparams.progressive_dc < 0 || cparams.progressive_dc > 2) {
        return false;
      }
      const bool dynamic_ar =
          cparams.butteraugli_distance >= kMinButteraugliForDynamicAR &&
          cparams.speed_tier <= SpeedTier::kWombat && cparams.epf != 0 &&
          !cparams.disable_perceptual_optimizations &&
          cparams.decoding_speed_tier < 3 &&
          (cparams.epf > 0 || cparams.butteraugli_distance >= 0.7f);
      if (dynamic_ar) {
        return false;
      }
    }
  }]=]
    [=[  std::vector<std::unique_ptr<BitWriter>> global_group_codes(
      streaming ? 0 : total_sections);]=]
    [=[  std::vector<std::unique_ptr<BitWriter>> global_group_codes(
      streaming ? 0 : total_sections);
  const bool use_dc_frame = (frame_header.flags & FrameHeader::kUseDcFrame) != 0;
  const FrameDimensions full_frame_dim = frame_header.ToFrameDimensions();
  Image3F full_dc;
  if (use_dc_frame) {
    JXL_ASSIGN_OR_RETURN(
        full_dc, Image3F::Create(memory_manager, full_frame_dim.xsize_blocks,
                                 full_frame_dim.ysize_blocks));
  }]=]
    [=[    JXL_RETURN_IF_ERROR(ComputeEncodingData(
        cparams, frame_info, metadata, frame_data, jpeg_data.get(), x0, y0,
        xsize, ysize, cms, pool, frame_header, *enc_modular, *enc_state,
        &group_codes, aux_out));
    JXL_ENSURE(enc_state->special_frames.empty());]=]
    [=[    JXL_RETURN_IF_ERROR(ComputeEncodingData(
        cparams, frame_info, metadata, frame_data, jpeg_data.get(), x0, y0,
        xsize, ysize, cms, pool, frame_header, *enc_modular, *enc_state,
        &group_codes, aux_out));
    JXL_ENSURE(enc_state->special_frames.empty());
    if (use_dc_frame) {
      const Rect dc_dst_rect(x0 / kBlockDim, y0 / kBlockDim,
                             enc_state->shared.dc_storage.xsize(),
                             enc_state->shared.dc_storage.ysize());
      JXL_RETURN_IF_ERROR(
          CopyImageTo(Rect(enc_state->shared.dc_storage),
                      enc_state->shared.dc_storage, dc_dst_rect, &full_dc));
    }]=]
    [=[      for (size_t j = 3; j < group_codes.size(); j++) {
        FrameDimensions patch_dim;
        patch_dim.Set(xsize, ysize, frame_header.group_size_shift,
                      /*max_hshift=*/0, /*max_vshift=*/0,
                      frame_header.encoding == FrameEncoding::kModular,
                      /*upsampling=*/1);
        size_t global_ac_idx =
            enc_modular->ComputeStreamingAbsoluteAcGroupId(i, j - 3, patch_dim);
        JXL_RETURN_IF_ERROR(group_codes[j]->Shrink());
        global_group_codes[2 + dc_group_order.size() + global_ac_idx] =
            std::move(group_codes[j]);
      }]=]
    [=[      FrameDimensions patch_dim;
      patch_dim.Set(xsize, ysize, frame_header.group_size_shift,
                    /*max_hshift=*/0, /*max_vshift=*/0,
                    frame_header.encoding == FrameEncoding::kModular,
                    /*upsampling=*/1);
      const size_t patch_num_groups = group_xsize * group_ysize;
      for (size_t pass = 0; pass < num_passes; ++pass) {
        for (size_t local_g = 0; local_g < patch_num_groups; ++local_g) {
          const size_t j = 3 + pass * patch_num_groups + local_g;
          size_t global_ac_idx =
              enc_modular->ComputeStreamingAbsoluteAcGroupId(i, local_g, patch_dim);
          JXL_RETURN_IF_ERROR(group_codes[j]->Shrink());
          global_group_codes[2 + dc_group_order.size() +
                             pass * full_frame_dim.num_groups + global_ac_idx] =
              std::move(group_codes[j]);
        }
      }]=]
    [=[    BitWriter combined{memory_manager};
    JXL_RETURN_IF_ERROR(WriteFrameHeader(frame_header, &combined, aux_out));]=]
    [=[    if (use_dc_frame) {
      CompressParams dc_cparams = cparams;
      dc_cparams.dots = Override::kOff;
      dc_cparams.noise = Override::kOff;
      dc_cparams.patches = Override::kOff;
      dc_cparams.gaborish = Override::kOff;
      dc_cparams.epf = 0;
      dc_cparams.resampling = 1;
      dc_cparams.ec_resampling = 1;
      dc_cparams.keep_invisible = Override::kOn;
      JXL_ENSURE(dc_cparams.progressive_dc > 0);
      dc_cparams.progressive_dc--;
      if (dc_cparams.progressive_dc == 0) {
        dc_cparams.modular_mode = true;
        dc_cparams.speed_tier = static_cast<SpeedTier>(
            std::max(static_cast<int>(SpeedTier::kTortoise),
                     static_cast<int>(dc_cparams.speed_tier) - 1));
        dc_cparams.butteraugli_distance =
            std::max(kMinButteraugliDistance * 0.02f,
                     cparams.butteraugli_distance * 0.02f);
      } else {
        dc_cparams.max_error_mode = true;
        for (size_t c = 0; c < 3; c++) {
          dc_cparams.max_error[c] = enc_state->shared.quantizer.MulDC()[c];
        }
        dc_cparams.butteraugli_distance =
            std::max(kMinButteraugliDistance,
                     cparams.butteraugli_distance * 0.1f);
      }
      auto ib = jxl::make_unique<ImageBundle>(memory_manager, &metadata->m);
      JXL_RETURN_IF_ERROR(ib->SetFromImage(
          std::move(full_dc),
          ColorEncoding::LinearSRGB(metadata->m.color_encoding.IsGray())));
      BitWriter special_frame{memory_manager};
      FrameInfo dc_frame_info;
      dc_frame_info.frame_type = FrameType::kDCFrame;
      dc_frame_info.dc_level = frame_header.dc_level + 1;
      dc_frame_info.ib_needs_color_transform = false;
      dc_frame_info.save_before_color_transform = true;
      JXL_RETURN_IF_ERROR(EncodeFrame(memory_manager, dc_cparams, dc_frame_info,
                                      metadata, *ib, cms, pool, &special_frame,
                                      nullptr));
      JXL_RETURN_IF_ERROR(
          AppendData(*output_processor, std::move(special_frame).TakeBytes()));
    }
    BitWriter combined{memory_manager};
    JXL_RETURN_IF_ERROR(WriteFrameHeader(frame_header, &combined, aux_out));]=])

# In streaming progressive-DC mode, defer encoding the kDCFrame until all DC
# groups have been processed and assembled into full_dc.
jxrc_jxl_source(enc_cache
    "  if (frame_header.flags & FrameHeader::kUseDcFrame) {"
    [=[  if ((frame_header.flags & FrameHeader::kUseDcFrame) &&
      enc_state->streaming_mode) {
    JXL_RETURN_IF_ERROR(CopyImageTo(dc, &shared.dc_storage));
    ZeroFillImage(&shared.quant_dc);
    shared.dc = &shared.dc_storage;
  } else if (frame_header.flags & FrameHeader::kUseDcFrame) {]=])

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
