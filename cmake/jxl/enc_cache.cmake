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
