#pragma once

#include "jxrc/converter.hpp"
#include <avif/avif.h>

inline avifPixelFormat avif_pixel_format(jxrc::AvifChroma chroma,
                                         avifPixelFormat fallback = AVIF_PIXEL_FORMAT_YUV444) {
    switch(chroma) {
    case jxrc::AvifChroma::yuv444: return AVIF_PIXEL_FORMAT_YUV444;
    case jxrc::AvifChroma::yuv420: return AVIF_PIXEL_FORMAT_YUV420;
    case jxrc::AvifChroma::yuv422: return AVIF_PIXEL_FORMAT_YUV422;
    default: return fallback;
    }
}
