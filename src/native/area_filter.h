#pragma once
#include "working_pixels.h"
#include "hdr_parallel.h"
#include <cmath>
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

// Pull-based separable area downscaler matching LinearAreaFilter math in O(dst_w) memory.
struct StreamingAreaResizer {
    unsigned src_w, src_h, dst_w, dst_h;
    unsigned src_cursor = 0;
    unsigned src_buf_y0 = 0;
    unsigned src_buf_rows = 0;
    unsigned next_sy = 0;
    unsigned cur_dy = 0;
    std::vector<LinearAreaFilter::Sum> row_acc;
    std::vector<LinearAreaFilter::Sum> next_acc;
    std::vector<float> src_buf;
    std::vector<LinearAreaFilter::Sum> h_buf;

    StreamingAreaResizer(unsigned sw, unsigned sh, unsigned dw, unsigned dh)
        : src_w(sw), src_h(sh), dst_w(dw), dst_h(dh), row_acc(dw), next_acc(dw) {}

    template<class ReadSrcStrip>
    bool read_strip(unsigned dst_y0, unsigned dst_rows, std::vector<float>& dst_strip,
                    ReadSrcStrip&& read_src) {
        if (!dst_rows || dst_y0 >= dst_h || dst_rows > dst_h - dst_y0 || dst_y0 != cur_dy) {
            return false;
        }
        dst_strip.resize(size_t(dst_w) * dst_rows * 4);
        const unsigned chunk_cap = 256u;
        for (unsigned dy_off = 0; dy_off < dst_rows; ++dy_off) {
            const unsigned dy = dst_y0 + dy_off;
            const double top = double(dy) * src_h / dst_h;
            const double bottom = double(dy + 1) * src_h / dst_h;
            const unsigned sy_end = std::min(src_h, unsigned(std::ceil(bottom)));
            while (next_sy < sy_end) {
                const unsigned sy = next_sy;
                if (sy >= src_buf_y0 + src_buf_rows) {
                    const unsigned chunk_rows = std::min(chunk_cap, src_h - src_cursor);
                    if (!chunk_rows || !read_src(src_cursor, chunk_rows, src_buf)) return false;
                    h_buf.resize(size_t(chunk_rows) * dst_w);
                    hdr_parallel_pixels(chunk_rows, hdr_pixel_jobs(size_t(chunk_rows) * src_w),
                                        [&](size_t begin, size_t end, unsigned) {
                        for (size_t r = begin; r < end; ++r) {
                            const float* srow = src_buf.data() + r * src_w * 4;
                            auto* hrow = h_buf.data() + r * dst_w;
                            for (unsigned dx = 0; dx < dst_w; ++dx) {
                                const double left = double(dx) * src_w / dst_w;
                                const double right = double(dx + 1) * src_w / dst_w;
                                const unsigned sx0 = unsigned(left);
                                const unsigned sx1 = std::min(src_w, unsigned(std::ceil(right)));
                                LinearAreaFilter::Sum acc{};
                                for (unsigned sx = sx0; sx < sx1; ++sx) {
                                    const double wx = std::min(right, double(sx + 1)) - std::max(left, double(sx));
                                    if (wx <= 0.0) continue;
                                    const float* p = srow + size_t(sx) * 4;
                                    const double a = std::isfinite(p[3]) ? std::clamp(p[3], 0.f, 1.f) : 0.f;
                                    for (unsigned c = 0; c < 3; ++c) {
                                        acc.rgb[c] += double(sanitize_working<float>(p[c])) * a * wx;
                                    }
                                    acc.alpha += a * wx;
                                    acc.area += wx;
                                }
                                hrow[dx] = acc;
                            }
                        }
                    });
                    src_buf_y0 = src_cursor;
                    src_buf_rows = chunk_rows;
                    src_cursor += chunk_rows;
                }
                const auto* hrow = h_buf.data() + size_t(sy - src_buf_y0) * dst_w;
                const double wy = std::min(bottom, double(sy + 1)) - std::max(top, double(sy));
                if (wy > 0.0) {
                    for (unsigned dx = 0; dx < dst_w; ++dx) {
                        const auto& h = hrow[dx];
                        auto& acc = row_acc[dx];
                        acc.rgb[0] += h.rgb[0] * wy;
                        acc.rgb[1] += h.rgb[1] * wy;
                        acc.rgb[2] += h.rgb[2] * wy;
                        acc.alpha  += h.alpha  * wy;
                        acc.area   += h.area   * wy;
                    }
                }
                if (dy + 1 < dst_h && double(sy + 1) > bottom) {
                    const double next_top = bottom;
                    const double next_bottom = double(dy + 2) * src_h / dst_h;
                    const double wy_next = std::min(next_bottom, double(sy + 1)) - next_top;
                    if (wy_next > 0.0) {
                        for (unsigned dx = 0; dx < dst_w; ++dx) {
                            const auto& h = hrow[dx];
                            auto& acc = next_acc[dx];
                            acc.rgb[0] += h.rgb[0] * wy_next;
                            acc.rgb[1] += h.rgb[1] * wy_next;
                            acc.rgb[2] += h.rgb[2] * wy_next;
                            acc.alpha  += h.alpha  * wy_next;
                            acc.area   += h.area   * wy_next;
                        }
                    }
                }
                ++next_sy;
            }
            float* out_row = dst_strip.data() + size_t(dy_off) * dst_w * 4;
            for (unsigned dx = 0; dx < dst_w; ++dx) {
                const auto& s = row_acc[dx];
                float* p = out_row + size_t(dx) * 4;
                for (unsigned c = 0; c < 3; ++c) {
                    p[c] = s.alpha > 0.0 ? float(s.rgb[c] / s.alpha) : 0.f;
                }
                p[3] = s.area > 0.0 ? float(s.alpha / s.area) : 0.f;
            }
            row_acc.swap(next_acc);
            std::fill(next_acc.begin(), next_acc.end(), LinearAreaFilter::Sum{});
            ++cur_dy;
        }
        return true;
    }
};
