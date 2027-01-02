# Skip dynamic AR heuristics in streaming progressive-DC mode because the
# kDCFrame is encoded after all DC groups complete. Use fixed epf_sharpness=4.
jxrc_jxl_source(enc_heuristics
    [=[  if (cparams.butteraugli_distance < kMinButteraugliForDynamicAR ||
      cparams.speed_tier > SpeedTier::kWombat ||
      frame_header.loop_filter.epf_iters == 0) {]=]
    [=[  if (cparams.butteraugli_distance < kMinButteraugliForDynamicAR ||
      cparams.speed_tier > SpeedTier::kWombat ||
      frame_header.loop_filter.epf_iters == 0 ||
      (enc_state->streaming_mode &&
       (frame_header.flags & FrameHeader::kUseDcFrame))) {]=])
