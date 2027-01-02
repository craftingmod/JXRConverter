# The global tree and token passes use only the prepared Modular streams.
# Also avoid allocating unused RGB planes and pre-Gaborish orig_opsin buffers,
# release JPEG/VarDCT coefficient, color, linear, masking, and per-group AC
# token buffers as soon as later stages no longer read them, and enable
# buffered (output_mode == 0) streaming for progressive DC+AC VarDCT frames.
jxrc_jxl_source(enc_frame
    # Modular / extra channels
    "/*do_color=*/cparams.modular_mode));" [=[/*do_color=*/cparams.modular_mode));
    if (!enc_state.streaming_mode) {
      color = Image3F();
      extra_channels.clear();
    }]=]
    # VarDCT OneShot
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
      frame_header.loop_filter.epf_iters > 0 &&
      !(enc_state->streaming_mode &&
        (frame_header.flags & FrameHeader::kUseDcFrame));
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
    # JPEG transcoding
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
    [=[      if (defer_jpeg_coeffs) {
        JXL_RETURN_IF_ERROR(ComputeJPEGTranscodingData(
            *jpeg_data, frame_header, pool, &enc_modular, &enc_state,
            /*defer_coeffs=*/true, &jpeg_scaled_qtable));
      } else {
        JXL_RETURN_IF_ERROR(ComputeJPEGTranscodingData(
            *jpeg_data, frame_header, pool, &enc_modular, &enc_state));
        for (auto& comp : const_cast<jpeg::JPEGData*>(jpeg_data)->components) {
          std::vector<jpeg::coeff_t>().swap(comp.coeffs);
        }
      }]=]
    [=[    JXL_RETURN_IF_ERROR(ComputeAllCoeffOrders(enc_state, frame_dim));]=]
    [=[    if (!defer_jpeg_coeffs) {
      JXL_RETURN_IF_ERROR(ComputeAllCoeffOrders(enc_state, frame_dim));
    }]=]
    [=[  if (frame_header.encoding == FrameEncoding::kVarDCT) {
    enc_state.passes.resize(enc_state.progressive_splitter.GetNumPasses());]=]
    [=[  const bool defer_jpeg_coeffs =
      jpeg_data != nullptr && !enc_state.streaming_mode &&
      enc_state.progressive_splitter.GetNumPasses() > 1;
  std::vector<int32_t> jpeg_scaled_qtable;
  if (frame_header.encoding == FrameEncoding::kVarDCT) {
    enc_state.passes.resize(enc_state.progressive_splitter.GetNumPasses());]=]
    [=[  JXL_RETURN_IF_ERROR(EncodeGroups(frame_header, &enc_state, &enc_modular, pool,
                                   group_codes, aux_out));]=]
    [=[  JXL_RETURN_IF_ERROR(EncodeGroups(frame_header, &enc_state, &enc_modular, pool,
                                   group_codes, aux_out,
                                   defer_jpeg_coeffs ? jpeg_data : nullptr,
                                   defer_jpeg_coeffs ? &jpeg_scaled_qtable : nullptr));]=]
    # Defer enc_state->coeffs allocation in ComputeJPEGTranscodingData
    [=[Status ComputeJPEGTranscodingData(const jpeg::JPEGData& jpeg_data,
                                  const FrameHeader& frame_header,
                                  ThreadPool* pool,
                                  ModularFrameEncoder* enc_modular,
                                  PassesEncoderState* enc_state) {]=]
    [=[Status ComputeJPEGTranscodingData(const jpeg::JPEGData& jpeg_data,
                                  const FrameHeader& frame_header,
                                  ThreadPool* pool,
                                  ModularFrameEncoder* enc_modular,
                                  PassesEncoderState* enc_state,
                                  bool defer_coeffs = false,
                                  std::vector<int32_t>* out_scaled_qtable = nullptr) {]=]
    [=[  enc_state->coeffs.clear();
  while (enc_state->coeffs.size() < enc_state->passes.size()) {
    JXL_ASSIGN_OR_RETURN(
        std::unique_ptr<ACImageT<int32_t>> coeffs,
        ACImageT<int32_t>::Make(memory_manager, kGroupDim * kGroupDim,
                                frame_dim.num_groups));
    enc_state->coeffs.emplace_back(std::move(coeffs));
  }]=]
    [=[  enc_state->coeffs.clear();
  if (defer_coeffs) {
    enc_state->coeffs.resize(enc_state->passes.size());
  } else {
    while (enc_state->coeffs.size() < enc_state->passes.size()) {
      JXL_ASSIGN_OR_RETURN(
          std::unique_ptr<ACImageT<int32_t>> coeffs,
          ACImageT<int32_t>::Make(memory_manager, kGroupDim * kGroupDim,
                                  frame_dim.num_groups));
      enc_state->coeffs.emplace_back(std::move(coeffs));
    }
  }]=]
    [=[  qe[static_cast<size_t>(AcStrategyType::DCT)] =
      QuantEncoding::RAW(std::move(qt));]=]
    [=[  if (out_scaled_qtable) {
    *out_scaled_qtable = scaled_qtable;
  }
  qe[static_cast<size_t>(AcStrategyType::DCT)] =
      QuantEncoding::RAW(std::move(qt));]=]
    [=[    for (auto& coeff : enc_state->coeffs) {
      coeff->ZeroFill();
    }]=]
    [=[    if (!defer_coeffs) {
      for (auto& coeff : enc_state->coeffs) {
        coeff->ZeroFill();
      }
    }]=]
    [=[      for (auto& coeff : enc_state->coeffs) {
        coeff->ZeroFillPlane(c);
      }]=]
    [=[      if (!defer_coeffs) {
        for (auto& coeff : enc_state->coeffs) {
          coeff->ZeroFillPlane(c);
        }
      }]=]
    [=[      int32_t* coeffs[kMaxNumPasses];
      for (size_t i = 0; i < enc_state->coeffs.size(); i++) {
        coeffs[i] = enc_state->coeffs[i]->PlaneRow(c, group_index, 0).ptr32;
      }]=]
    [=[      int32_t* coeffs[kMaxNumPasses];
      if (!defer_coeffs) {
        for (size_t i = 0; i < enc_state->coeffs.size(); i++) {
          coeffs[i] = enc_state->coeffs[i]->PlaneRow(c, group_index, 0).ptr32;
        }
      }]=]
    [=[          enc_state->progressive_splitter.SplitACCoefficients(
              block, AcStrategy::FromRawStrategy(AcStrategyType::DCT), bx, by,
              coeffs);
          for (size_t i = 0; i < enc_state->coeffs.size(); i++) {
            coeffs[i] += kDCTBlockSize;
          }]=]
    [=[          if (!defer_coeffs) {
            enc_state->progressive_splitter.SplitACCoefficients(
                block, AcStrategy::FromRawStrategy(AcStrategyType::DCT), bx, by,
                coeffs);
            for (size_t i = 0; i < enc_state->coeffs.size(); i++) {
              coeffs[i] += kDCTBlockSize;
            }
          }]=]
    [=[Status EncodeGroups(const FrameHeader& frame_header,
                    PassesEncoderState* enc_state,
                    ModularFrameEncoder* enc_modular, ThreadPool* pool,
                    std::vector<std::unique_ptr<BitWriter>>* group_codes,
                    AuxOut* aux_out) {]=]
    [=[Status EncodeGroups(const FrameHeader& frame_header,
                    PassesEncoderState* enc_state,
                    ModularFrameEncoder* enc_modular, ThreadPool* pool,
                    std::vector<std::unique_ptr<BitWriter>>* group_codes,
                    AuxOut* aux_out,
                    const jpeg::JPEGData* jpeg_data = nullptr,
                    const std::vector<int32_t>* jpeg_scaled_qtable = nullptr) {]=]
    [=[Status ComputeAllCoeffOrders(PassesEncoderState& enc_state,
                             const FrameDimensions& frame_dim) {]=]
    [=[Status ComputeAllCoeffOrders(PassesEncoderState& enc_state,
                             const FrameDimensions& frame_dim,
                             int single_pass = -1) {]=]
    [=[  enc_state.used_orders.resize(enc_state.progressive_splitter.GetNumPasses());
  for (size_t i = 0; i < enc_state.progressive_splitter.GetNumPasses(); i++) {
    JXL_RETURN_IF_ERROR(ComputeCoeffOrder(]=]
    [=[  const size_t num_passes = enc_state.progressive_splitter.GetNumPasses();
  if (single_pass < 0 || enc_state.used_orders.size() != num_passes) {
    enc_state.used_orders.resize(num_passes);
  }
  const size_t pass_begin = single_pass >= 0 ? static_cast<size_t>(single_pass) : 0;
  const size_t pass_end = single_pass >= 0 ? static_cast<size_t>(single_pass) + 1 : num_passes;
  for (size_t i = pass_begin; i < pass_end; i++) {
    JXL_RETURN_IF_ERROR(ComputeCoeffOrder(]=]
    [=[  enc_state.used_acs |= used_orders_info.first;
  return true;
}]=]
    [=[  if (single_pass < 0 || static_cast<size_t>(single_pass) + 1 == num_passes) {
    enc_state.used_acs |= used_orders_info.first;
  }
  return true;
}]=]
    # Add FillJPEGTranscodingPassCoeffs (only used when defer_jpeg_coeffs is true)
    [=[Status TokenizeAllCoefficients(const FrameHeader& frame_header,
                               ThreadPool* pool,
                               PassesEncoderState* enc_state) {]=]
    [=[Status FillJPEGTranscodingPassCoeffs(
    const jpeg::JPEGData& jpeg_data, const FrameHeader& frame_header,
    const std::vector<int32_t>& scaled_qtable, PassesEncoderState* enc_state,
    size_t pass_idx) {
  PassesSharedState& shared = enc_state->shared;
  const FrameDimensions& frame_dim = shared.frame_dim;
  const size_t xsize_blocks = frame_dim.xsize_blocks;
  const size_t ysize_blocks = frame_dim.ysize_blocks;
  const size_t num_passes = enc_state->passes.size();
  JXL_ASSIGN_OR_RETURN(
      enc_state->coeffs[pass_idx],
      ACImageT<int32_t>::Make(enc_state->memory_manager(), kGroupDim * kGroupDim,
                              frame_dim.num_groups));
  if (!frame_header.chroma_subsampling.Is444()) {
    enc_state->coeffs[pass_idx]->ZeroFill();
  }
  auto jpeg_c_map =
      JpegOrder(frame_header.color_transform, jpeg_data.components.size() == 1);
  auto jpeg_row = [&](size_t c, size_t y) {
    return jpeg_data.components[jpeg_c_map[c]].coeffs.data() +
           jpeg_data.components[jpeg_c_map[c]].width_in_blocks * kDCTBlockSize * y;
  };
  for (size_t c : {1, 0, 2}) {
    if (jpeg_data.components.size() == 1 && c != 1) {
      enc_state->coeffs[pass_idx]->ZeroFillPlane(c);
      continue;
    }
    const size_t hshift = frame_header.chroma_subsampling.HShift(c);
    const size_t vshift = frame_header.chroma_subsampling.VShift(c);
    ImageSB& map = (c == 0 ? shared.cmap.ytox_map : shared.cmap.ytob_map);
    for (size_t group_index = 0; group_index < frame_dim.num_groups; group_index++) {
      const size_t gx = group_index % frame_dim.xsize_groups;
      const size_t gy = group_index / frame_dim.xsize_groups;
      int32_t* dst = enc_state->coeffs[pass_idx]->PlaneRow(c, group_index, 0).ptr32;
      int32_t block[64], scratch[kMaxNumPasses][64];
      int32_t* pass_ptrs[kMaxNumPasses];
      for (size_t by = gy * kGroupDimInBlocks;
           by < ysize_blocks && by < (gy + 1) * kGroupDimInBlocks; ++by) {
        if ((by >> vshift) << vshift != by) continue;
        const int16_t* JXL_RESTRICT inputjpeg = jpeg_row(c, by >> vshift);
        const int16_t* JXL_RESTRICT inputjpegY = jpeg_row(1, by);
        const int8_t* JXL_RESTRICT cm = map.ConstRow(by / kColorTileDimInBlocks);
        for (size_t bx = gx * kGroupDimInBlocks;
             bx < xsize_blocks && bx < (gx + 1) * kGroupDimInBlocks; ++bx) {
          if ((bx >> hshift) << hshift != bx) continue;
          const size_t base = (bx >> hshift) * kDCTBlockSize;
          if (c == 1 || !enc_state->cparams.force_cfl_jpeg_recompression ||
              !frame_header.chroma_subsampling.Is444()) {
            for (size_t y = 0; y < 8; y++)
              for (size_t x = 0; x < 8; x++)
                block[x * 8 + y] = inputjpeg[base + y * 8 + x];
          } else {
            const int32_t scale = ColorCorrelation::RatioJPEG(cm[bx / kColorTileDimInBlocks]);
            for (size_t y = 0; y < 8; y++) {
              for (size_t x = 0; x < 8; x++) {
                const int coeffpos = y * 8 + x;
                const int Y = inputjpegY[kDCTBlockSize * bx + coeffpos];
                const int QChroma = inputjpeg[kDCTBlockSize * bx + coeffpos];
                const int coeff_scale =
                    (scale * scaled_qtable[kDCTBlockSize * c + coeffpos] +
                     (1 << (kCFLFixedPointPrecision - 1))) >> kCFLFixedPointPrecision;
                const int cfl_factor =
                    (Y * coeff_scale + (1 << (kCFLFixedPointPrecision - 1))) >> kCFLFixedPointPrecision;
                block[x * 8 + y] = QChroma - cfl_factor;
              }
            }
          }
          for (size_t p = 0; p < num_passes; p++)
            pass_ptrs[p] = (p == pass_idx) ? dst : scratch[p];
          enc_state->progressive_splitter.SplitACCoefficients(
              block, AcStrategy::FromRawStrategy(AcStrategyType::DCT), bx, by, pass_ptrs);
          dst += kDCTBlockSize;
        }
      }
    }
  }
  return true;
}

Status TokenizeAllCoefficients(const FrameHeader& frame_header,
                               ThreadPool* pool,
                               PassesEncoderState* enc_state,
                               int single_pass = -1) {]=]
    [=[    for (size_t idx_pass = 0; idx_pass < enc_state->passes.size(); idx_pass++) {
      JXL_ENSURE(enc_state->coeffs[idx_pass]->Type() == ACType::k32);]=]
    [=[    const size_t idx_begin = single_pass >= 0 ? static_cast<size_t>(single_pass) : 0;
    const size_t idx_end = single_pass >= 0 ? static_cast<size_t>(single_pass) + 1 : enc_state->passes.size();
    for (size_t idx_pass = idx_begin; idx_pass < idx_end; idx_pass++) {
      JXL_ENSURE(enc_state->coeffs[idx_pass]->Type() == ACType::k32);]=]
    [=[    JXL_RETURN_IF_ERROR(
        TokenizeAllCoefficients(frame_header, pool, &enc_state));]=]
    [=[    if (!(!enc_state.streaming_mode && enc_state.passes.size() > 1)) {
      JXL_RETURN_IF_ERROR(
          TokenizeAllCoefficients(frame_header, pool, &enc_state));
      enc_state.coeffs.clear();
    }]=]
    # Pass-by-pass entropy coding inside EncodeGroups
    [=[Status EncodeGlobalACInfo(PassesEncoderState* enc_state, BitWriter* writer,
                          ModularFrameEncoder* enc_modular, AuxOut* aux_out) {]=]
    [=[Status EncodeGlobalACInfo(PassesEncoderState* enc_state, BitWriter* writer,
                          ModularFrameEncoder* enc_modular, AuxOut* aux_out,
                          int single_pass = -1) {]=]
    [=[  JXL_RETURN_IF_ERROR(DequantMatricesEncode(memory_manager, shared.matrices,
                                            writer, LayerType::Quant, aux_out,
                                            enc_modular));
  size_t num_histo_bits = CeilLog2Nonzero(shared.frame_dim.num_groups);
  if (!enc_state->streaming_mode && num_histo_bits != 0) {
    JXL_RETURN_IF_ERROR(
        writer->WithMaxBits(num_histo_bits, LayerType::Ac, aux_out, [&] {
          writer->Write(num_histo_bits, shared.num_histograms - 1);
          return true;
        }));
  }

  for (size_t i = 0; i < enc_state->progressive_splitter.GetNumPasses(); i++) {]=]
    [=[  if (single_pass < 0 || single_pass == -2) {
    JXL_RETURN_IF_ERROR(DequantMatricesEncode(memory_manager, shared.matrices,
                                              writer, LayerType::Quant, aux_out,
                                              enc_modular));
    size_t num_histo_bits = CeilLog2Nonzero(shared.frame_dim.num_groups);
    if (!enc_state->streaming_mode && num_histo_bits != 0) {
      JXL_RETURN_IF_ERROR(
          writer->WithMaxBits(num_histo_bits, LayerType::Ac, aux_out, [&] {
            writer->Write(num_histo_bits, shared.num_histograms - 1);
            return true;
          }));
    }
  }
  const size_t pass_begin = single_pass >= 0 ? static_cast<size_t>(single_pass) : 0;
  const size_t pass_end = single_pass == -2 ? 0
                          : single_pass >= 0 ? static_cast<size_t>(single_pass) + 1
                                             : enc_state->progressive_splitter.GetNumPasses();
  for (size_t i = pass_begin; i < pass_end; i++) {]=]
    [=[  if (frame_header.encoding == FrameEncoding::kVarDCT) {
    JXL_RETURN_IF_ERROR(EncodeGlobalACInfo(
        enc_state, get_output(global_ac_index), enc_modular, aux_out));
  }]=]
    [=[  const bool defer_jpeg_coeffs =
      jpeg_data != nullptr && jpeg_scaled_qtable != nullptr &&
      !enc_state->streaming_mode &&
      frame_header.encoding == FrameEncoding::kVarDCT && num_passes > 1;
  const bool defer_tokenize =
      defer_jpeg_coeffs || (!enc_state->streaming_mode &&
                            frame_header.encoding == FrameEncoding::kVarDCT &&
                            num_passes > 1 && !enc_state->coeffs.empty());
  if (frame_header.encoding == FrameEncoding::kVarDCT) {
    JXL_RETURN_IF_ERROR(EncodeGlobalACInfo(
        enc_state, get_output(global_ac_index), enc_modular, aux_out,
        defer_tokenize ? -2 : -1));
  }
  if (defer_tokenize) {
    for (size_t i = 0; i < num_passes; i++) {
      if (defer_jpeg_coeffs) {
        JXL_RETURN_IF_ERROR(FillJPEGTranscodingPassCoeffs(
            *jpeg_data, frame_header, *jpeg_scaled_qtable, enc_state, i));
        JXL_RETURN_IF_ERROR(ComputeAllCoeffOrders(
            *enc_state, frame_dim, static_cast<int>(i)));
      }
      JXL_RETURN_IF_ERROR(TokenizeAllCoefficients(
          frame_header, pool, enc_state, static_cast<int>(i)));
      enc_state->coeffs[i].reset();
      JXL_RETURN_IF_ERROR(EncodeGlobalACInfo(
          enc_state, get_output(global_ac_index), enc_modular, aux_out,
          static_cast<int>(i)));
      const auto encode_pass_group = [&](const uint32_t group_index,
                                         const size_t thread) -> Status {
        JXL_RETURN_IF_ERROR(EncodeGroupTokenizedCoefficients(
            group_index, i, enc_state->histogram_idx[group_index], *enc_state,
            ac_group_code(i, group_index), aux_outs[thread].get()));
        std::vector<Token>().swap(enc_state->passes[i].ac_tokens[group_index]);
        return true;
      };
      JXL_RETURN_IF_ERROR(RunOnPool(pool, 0, num_groups, resize_aux_outs,
                                    encode_pass_group, "EncodeGroupCoefficients"));
      std::vector<std::vector<Token>>().swap(enc_state->passes[i].ac_tokens);
    }
    enc_state->coeffs.clear();
    if (defer_jpeg_coeffs) {
      for (auto& comp : const_cast<jpeg::JPEGData*>(jpeg_data)->components) {
        std::vector<jpeg::coeff_t>().swap(comp.coeffs);
      }
    }
  }]=]
    [=[      if (frame_header.encoding == FrameEncoding::kVarDCT) {
        JXL_RETURN_IF_ERROR(EncodeGroupTokenizedCoefficients(
            group_index, i, enc_state->histogram_idx[group_index], *enc_state,
            ac_group_code(i, group_index), my_aux_out));
      }]=]
    [=[      if (frame_header.encoding == FrameEncoding::kVarDCT && !defer_tokenize) {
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
    # Progressive DC+AC streaming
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
