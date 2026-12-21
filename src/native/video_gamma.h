#pragma once

#include "jxrc/converter.hpp"
#include <cmath>

/** Encoded sRGB [0,1] → linear light [0,1]. */
inline float srgb_eotf(float s) {
    if (!std::isfinite(s) || s <= 0.f) return 0.f;
    if (s >= 1.f) return 1.f;
    if (s <= 0.04045f) return s / 12.92f;
    return std::pow((s + 0.055f) / 1.055f, 2.4f);
}

namespace jxrc {

// Convert a normalized output code to the linear-light shoulder once per frame.
inline double linear_shoulder(double fraction,std::optional<SdrVideoGamma> gamma) {
    if(!gamma)return fraction;
    switch(*gamma) {
    case SdrVideoGamma::srgb:return srgb_eotf(float(fraction));
    case SdrVideoGamma::gamma22:return std::pow(fraction,2.2);
    case SdrVideoGamma::gamma24:return std::pow(fraction,2.4);
    case SdrVideoGamma::automatic:
    case SdrVideoGamma::rec709:
        return fraction<4.5*.0180539685?fraction/4.5:
            std::pow((fraction+.09929682680944)/1.09929682680944,1./.45);
    }
    return fraction;
}

float sdr_video_oetf(float linear,SdrVideoGamma gamma);

} // namespace jxrc
