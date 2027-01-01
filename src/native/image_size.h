#pragma once
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <stdexcept>
#include <string>
#include <utility>

// The largest in-memory working representation is RGBA float32. This checks
// arithmetic and addressability, not an arbitrary image-resolution ceiling.
inline bool fits_working_image(uint64_t width,uint64_t height) {
    return width && height && width<=std::numeric_limits<size_t>::max()/16/height;
}

struct ResizeLimits {
    unsigned max_width = 0;
    unsigned max_height = 0;
    uint64_t max_resolution = 0;

    bool active() const { return max_width || max_height || max_resolution; }
    bool is_pure_max_edge() const {
        return max_width && max_width == max_height && !max_resolution;
    }

    std::pair<unsigned, unsigned> fit(unsigned w, unsigned h) const {
        if (!w || !h || !active()) return {w, h};
        unsigned best_w = w, best_h = h;
        double best_scale = 1.0;

        if (max_width && w > max_width) {
            const double s = double(max_width) / double(w);
            if (s < best_scale) {
                best_scale = s;
                best_w = max_width;
                best_h = std::max(1u, static_cast<unsigned>(uint64_t(h) * max_width / w));
            }
        }
        if (max_height && h > max_height) {
            const double s = double(max_height) / double(h);
            if (s < best_scale) {
                best_scale = s;
                best_w = std::max(1u, static_cast<unsigned>(uint64_t(w) * max_height / h));
                best_h = max_height;
            }
        }
        if (max_resolution && uint64_t(best_w) * uint64_t(best_h) > max_resolution) {
            const double res_scale = std::sqrt(double(max_resolution) / (double(w) * double(h)));
            unsigned nw = std::max(1u, std::min(best_w, static_cast<unsigned>(std::lround(double(w) * res_scale))));
            unsigned nh = std::max(1u, std::min(best_h, static_cast<unsigned>(std::lround(double(h) * res_scale))));
            const double aspect = double(w) / double(h);
            while (uint64_t(nw) * uint64_t(nh) > max_resolution && (nw > 1 || nh > 1)) {
                if (nw > 1 && nh > 1) {
                    const double err_w = std::abs(double(nw - 1) / double(nh) - aspect);
                    const double err_h = std::abs(double(nw) / double(nh - 1) - aspect);
                    if (err_w <= err_h) --nw;
                    else --nh;
                } else if (nw > 1) {
                    --nw;
                } else {
                    --nh;
                }
            }
            best_w = nw;
            best_h = nh;
        }
        if (max_width && best_w > max_width) best_w = max_width;
        if (max_height && best_h > max_height) best_h = max_height;
        return {best_w, best_h};
    }

    bool would_resize(unsigned w, unsigned h) const {
        if (!active() || !w || !h) return false;
        const auto [nw, nh] = fit(w, h);
        return nw != w || nh != h;
    }

    bool would_resize_any_orientation(unsigned w, unsigned h) const {
        if (!active() || !w || !h) return false;
        return would_resize(w, h) || (max_width != max_height && would_resize(h, w));
    }
};

inline unsigned parse_edge_component(const std::string& s, const char* label) {
    if (s.empty() || s[0] == '-' || s[0] == '+')
        throw std::invalid_argument(std::string("Invalid ") + label + ": " + s);
    for (unsigned char c : s) {
        if (c < '0' || c > '9')
            throw std::invalid_argument(std::string("Invalid ") + label + ": " + s);
    }
    const unsigned long long v = std::stoull(s);
    if (v > 65535ull)
        throw std::invalid_argument(std::string(label) + " must be between 0 and 65535");
    return static_cast<unsigned>(v);
}

inline void parse_max_edge_spec(const std::string& spec, unsigned& max_edge, unsigned& max_width, unsigned& max_height) {
    if (spec.empty()) throw std::invalid_argument("max-edge cannot be empty");
    const size_t x = spec.find_first_of("xX");
    if (x == std::string::npos) {
        max_edge = parse_edge_component(spec, "max-edge");
        max_width = 0;
        max_height = 0;
        return;
    }
    if (spec.find_first_of("xX", x + 1) != std::string::npos)
        throw std::invalid_argument("Invalid max-edge format (expected N or WxH): " + spec);
    max_edge = 0;
    max_width = parse_edge_component(spec.substr(0, x), "max-edge width");
    max_height = parse_edge_component(spec.substr(x + 1), "max-edge height");
}

inline uint64_t parse_max_resolution_spec(const std::string& spec) {
    if (spec.empty()) throw std::invalid_argument("max-resolution cannot be empty");
    const size_t n = spec.size();
    const bool has_mp = n >= 2 &&
        (spec[n - 2] == 'm' || spec[n - 2] == 'M') &&
        (spec[n - 1] == 'p' || spec[n - 1] == 'P');
    if (has_mp) {
        const std::string num = spec.substr(0, n - 2);
        if (num.empty() || num[0] == '-' || num[0] == '+' || num[0] == ' ' || num[0] == '\t')
            throw std::invalid_argument("Invalid max-resolution: " + spec);
        size_t pos = 0;
        const double mp = std::stod(num, &pos);
        if (pos != num.size() || !std::isfinite(mp) || mp < 0.0)
            throw std::invalid_argument("Invalid max-resolution: " + spec);
        if (mp > 1e10)
            throw std::invalid_argument("max-resolution is too large: " + spec);
        return static_cast<uint64_t>(std::llround(mp * 1000000.0));
    }
    if (spec[0] == '-' || spec[0] == '+')
        throw std::invalid_argument("Invalid max-resolution: " + spec);
    for (unsigned char c : spec) {
        if (c < '0' || c > '9')
            throw std::invalid_argument("Invalid max-resolution (expected pixels or <N>MP): " + spec);
    }
    return static_cast<uint64_t>(std::stoull(spec));
}

inline unsigned parse_crop_coord(const std::string& s, const char* label) {
    if (s.empty() || s[0] == '-' || s[0] == '+')
        throw std::invalid_argument(std::string("Invalid ") + label + ": " + s);
    for (unsigned char c : s) {
        if (c < '0' || c > '9')
            throw std::invalid_argument(std::string("Invalid ") + label + ": " + s);
    }
    const unsigned long long v = std::stoull(s);
    if (v > 65535ull)
        throw std::invalid_argument(std::string(label) + " must be between 0 and 65535");
    return static_cast<unsigned>(v);
}

inline void parse_crop_spec(const std::string& spec, unsigned& x, unsigned& y, unsigned& w, unsigned& h) {
    if (spec.empty()) throw std::invalid_argument("--crop cannot be empty");
    const size_t x_pos = spec.find_first_of("xX");
    const size_t plus1 = spec.find('+');
    const size_t plus2 = (plus1 == std::string::npos) ? std::string::npos : spec.find('+', plus1 + 1);
    if (x_pos == std::string::npos || plus1 == std::string::npos || plus2 == std::string::npos ||
        x_pos >= plus1 || spec.find('+', plus2 + 1) != std::string::npos ||
        spec.find_first_of("xX", x_pos + 1) != std::string::npos) {
        throw std::invalid_argument("Invalid --crop format (expected WxH+X+Y): " + spec);
    }
    w = parse_crop_coord(spec.substr(0, x_pos), "crop width");
    h = parse_crop_coord(spec.substr(x_pos + 1, plus1 - x_pos - 1), "crop height");
    x = parse_crop_coord(spec.substr(plus1 + 1, plus2 - plus1 - 1), "crop x");
    y = parse_crop_coord(spec.substr(plus2 + 1), "crop y");
    if (!w || !h)
        throw std::invalid_argument("Crop width and height must be positive");
}
