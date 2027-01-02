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
