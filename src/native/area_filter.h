#pragma once
#include "working_pixels.h"
#include <cstdint>
#include <vector>
#include <memory>
#include <mutex>

// Accumulate linear RGBA fragments using the same fractional footprints as
// scale_rgba_working. Concurrent decoder callbacks may arrive out of order.
struct LinearAreaFilter {
    struct Sum {
        double rgb[3]{}, alpha = 0, area = 0;
    };
    unsigned w, h, nw, nh;
    float scale;
    std::vector<Sum> sums;
    std::mutex rows[64];

    LinearAreaFilter(unsigned width, unsigned height, unsigned target_w, unsigned target_h, float factor)
        : w(width), h(height), nw(target_w), nh(target_h), scale(factor), sums(size_t(nw) * nh) {}

    static std::unique_ptr<LinearAreaFilter> create(unsigned w, unsigned h, unsigned limit, float scale = 1.f) {
        const unsigned edge = std::max(w, h);
        if (!limit || edge <= limit) return {};
        const unsigned nw = std::max(1u, unsigned(uint64_t(w) * limit / edge));
        const unsigned nh = std::max(1u, unsigned(uint64_t(h) * limit / edge));
        // Near native size the sums would cost more than a full float frame.
        if (size_t(nw) * nh > size_t(w) * h * 4 * sizeof(float) / sizeof(Sum)) return {};
        return std::make_unique<LinearAreaFilter>(w, h, nw, nh, scale);
    }

    static void accept(void* context, size_t x, size_t y, size_t count, const void* buffer) {
        auto& f = *static_cast<LinearAreaFilter*>(context);
        f.add(x, y, count, static_cast<const float*>(buffer));
    }

    void add(size_t x, size_t y, size_t count, const float* pixels) {
        const size_t end = x + count;
        for (size_t dy = uint64_t(y) * nh / h; dy < nh; ++dy) {
            const double top = double(dy) * h / nh;
            if (top >= y + 1) break;
            const double bottom = double(dy + 1) * h / nh;
            const double wy = std::min(bottom, double(y + 1)) - std::max(top, double(y));
            std::lock_guard<std::mutex> lock(rows[dy % 64]);
            for (size_t dx = uint64_t(x) * nw / w; dx < nw; ++dx) {
                const double left = double(dx) * w / nw;
                if (left >= end) break;
                const double right = double(dx + 1) * w / nw;
                auto& sum = sums[dy * nw + dx];
                for (size_t sx = std::max(x, size_t(left)); sx < end && sx < right; ++sx) {
                    const double weight = wy * (std::min(right, double(sx + 1)) - std::max(left, double(sx)));
                    const float* p = pixels + (sx - x) * 4;
                    const double a = std::isfinite(p[3]) ? std::clamp(p[3], 0.f, 1.f) : 0.f;
                    for (unsigned c = 0; c < 3; ++c)
                        sum.rgb[c] += double(sanitize_working<float>(p[c] * scale)) * a * weight;
                    sum.alpha += a * weight;
                    sum.area += weight;
                }
            }
        }
    }

    void finish(std::vector<float>& out) const {
        out.resize(sums.size() * 4);
        for (size_t i = 0; i < sums.size(); ++i) {
            const auto& s = sums[i];
            for (unsigned c = 0; c < 3; ++c)
                out[i * 4 + c] = s.alpha > 0 ? float(s.rgb[c] / s.alpha) : 0.f;
            out[i * 4 + 3] = s.area > 0 ? float(s.alpha / s.area) : 0.f;
        }
    }
};
