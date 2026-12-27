#include "codec_api.h"
#include <stdexcept>

// Non-GPL stub used when JXRC_ENABLE_GPL=OFF.
std::vector<float> tone_map_mpcvr_base(std::vector<float>, uhdr_color_gamut_t, double) {
    throw std::runtime_error("MPCVR tone mapper is disabled in this non-GPL build (JXRC_ENABLE_GPL=OFF)");
}
