#pragma once

#include "hdr_parallel.h"
#include <algorithm>
#include <cstdint>
#include <cstring>
#include <stdexcept>
#include <string>
#include <vector>

inline unsigned rotate_degrees_to_orientation(unsigned degrees) {
    switch (degrees) {
    case 0: return 1;
    case 90: return 6;
    case 180: return 3;
    case 270: return 8;
    default: throw std::invalid_argument("Rotation must be 0, 90, 180, or 270 degrees");
    }
}

inline unsigned flip_mode_to_orientation(bool horizontal, bool vertical) {
    if (horizontal && vertical) return 3;
    if (horizontal) return 2;
    if (vertical) return 4;
    return 1;
}

inline unsigned compose_orientation(unsigned first, unsigned second) {
    if (first < 1 || first > 8) first = 1;
    if (second < 1 || second > 8) second = 1;
    // Exact D4 multiplication table: applying `first`, then `second`.
    static constexpr uint8_t kTable[8][8] = {
        {1, 2, 3, 4, 5, 6, 7, 8},
        {2, 1, 4, 3, 8, 7, 6, 5},
        {3, 4, 1, 2, 7, 8, 5, 6},
        {4, 3, 2, 1, 6, 5, 8, 7},
        {5, 6, 7, 8, 1, 2, 3, 4},
        {6, 5, 8, 7, 4, 3, 2, 1},
        {7, 8, 5, 6, 3, 4, 1, 2},
        {8, 7, 6, 5, 2, 1, 4, 3},
    };
    return kTable[first - 1][second - 1];
}

template<class Sample>
void crop_image(std::vector<Sample>& pixels, unsigned& width, unsigned& height,
                unsigned x, unsigned y, unsigned crop_w, unsigned crop_h,
                unsigned samples_per_pixel = 4) {
    if (pixels.empty()) return;
    if (!crop_w || !crop_h || x >= width || y >= height ||
        crop_w > width - x || crop_h > height - y) {
        throw std::invalid_argument(
            "Crop rectangle " + std::to_string(crop_w) + "x" + std::to_string(crop_h) +
            "+" + std::to_string(x) + "+" + std::to_string(y) +
            " exceeds image bounds " + std::to_string(width) + "x" + std::to_string(height));
    }
    if (x == 0 && y == 0 && crop_w == width && crop_h == height) return;
    const size_t src_row_stride = size_t(width) * samples_per_pixel;
    const size_t dst_row_stride = size_t(crop_w) * samples_per_pixel;
    std::vector<Sample> cropped(size_t(crop_h) * dst_row_stride);
    hdr_parallel_pixels(crop_h, hdr_pixel_jobs(size_t(crop_w) * crop_h), [&](size_t begin, size_t end, unsigned) {
        for (size_t row = begin; row < end; ++row) {
            const Sample* src = pixels.data() + (size_t(y) + row) * src_row_stride + size_t(x) * samples_per_pixel;
            Sample* dst = cropped.data() + row * dst_row_stride;
            std::copy_n(src, dst_row_stride, dst);
        }
    });
    width = crop_w;
    height = crop_h;
    pixels.swap(cropped);
}

template<class Sample>
void flip_image(std::vector<Sample>& pixels, unsigned width, unsigned height,
                bool horizontal, bool vertical, unsigned samples_per_pixel = 4) {
    if (pixels.empty() || (!horizontal && !vertical)) return;
    const size_t row_stride = size_t(width) * samples_per_pixel;
    if (horizontal && vertical) {
        const size_t total = size_t(width) * height;
        const size_t half = total / 2;
        hdr_parallel_pixels(half, hdr_pixel_jobs(total), [&](size_t begin, size_t end, unsigned) {
            for (size_t i = begin; i < end; ++i) {
                Sample* a = pixels.data() + i * samples_per_pixel;
                Sample* b = pixels.data() + (total - 1 - i) * samples_per_pixel;
                for (unsigned c = 0; c < samples_per_pixel; ++c) std::swap(a[c], b[c]);
            }
        });
        return;
    }
    if (horizontal) {
        const unsigned half_w = width / 2;
        hdr_parallel_pixels(height, hdr_pixel_jobs(size_t(width) * height), [&](size_t begin, size_t end, unsigned) {
            for (size_t y = begin; y < end; ++y) {
                Sample* row = pixels.data() + y * row_stride;
                for (unsigned x = 0; x < half_w; ++x) {
                    Sample* a = row + size_t(x) * samples_per_pixel;
                    Sample* b = row + size_t(width - 1 - x) * samples_per_pixel;
                    for (unsigned c = 0; c < samples_per_pixel; ++c) std::swap(a[c], b[c]);
                }
            }
        });
        return;
    }
    // Vertical only
    const unsigned half_h = height / 2;
    hdr_parallel_pixels(half_h, hdr_pixel_jobs(size_t(width) * half_h), [&](size_t begin, size_t end, unsigned) {
        for (size_t y = begin; y < end; ++y) {
            Sample* row_a = pixels.data() + y * row_stride;
            Sample* row_b = pixels.data() + size_t(height - 1 - y) * row_stride;
            std::swap_ranges(row_a, row_a + row_stride, row_b);
        }
    });
}

template<class Sample>
void transpose_image_inplace(std::vector<Sample>& pixels, unsigned& width, unsigned& height,
                             unsigned samples_per_pixel = 4,
                             size_t inplace_threshold_bytes = 16u * 1024u * 1024u) {
    if (pixels.empty() || width == 0 || height == 0 || samples_per_pixel == 0) return;
    const unsigned w = width, h = height;
    const size_t spp = samples_per_pixel;
    const size_t pixel_bytes = spp * sizeof(Sample);

    // Square images transpose completely in-place with zero heap allocation.
    if (w == h) {
        const unsigned kTile = (pixel_bytes >= 16) ? 16u : 32u;
        const unsigned tiles = (w + kTile - 1u) / kTile;
        const size_t pair_rows = (tiles + 1u) / 2u;
        hdr_parallel_pixels(pair_rows, hdr_pixel_jobs(size_t(w) * h), [&](size_t begin, size_t end, unsigned) {
            auto swap_tile_row = [&](unsigned ty) {
                const unsigned y0 = ty * kTile;
                const unsigned y1 = std::min(y0 + kTile, h);
                // Diagonal tile (ty, ty)
                for (unsigned y = y0; y < y1; ++y) {
                    for (unsigned x = y + 1; x < y1; ++x) {
                        Sample* a = pixels.data() + (size_t(y) * w + x) * spp;
                        Sample* b = pixels.data() + (size_t(x) * w + y) * spp;
                        for (size_t c = 0; c < spp; ++c) std::swap(a[c], b[c]);
                    }
                }
                // Upper-triangular off-diagonal tiles (ty, tx) with tx > ty
                for (unsigned tx = ty + 1; tx < tiles; ++tx) {
                    const unsigned x0 = tx * kTile;
                    const unsigned x1 = std::min(x0 + kTile, w);
                    for (unsigned y = y0; y < y1; ++y) {
                        for (unsigned x = x0; x < x1; ++x) {
                            Sample* a = pixels.data() + (size_t(y) * w + x) * spp;
                            Sample* b = pixels.data() + (size_t(x) * w + y) * spp;
                            for (size_t c = 0; c < spp; ++c) std::swap(a[c], b[c]);
                        }
                    }
                }
            };
            for (size_t r = begin; r < end; ++r) {
                const unsigned ty_a = unsigned(r);
                swap_tile_row(ty_a);
                const unsigned ty_b = tiles - 1u - ty_a;
                if (ty_b != ty_a) swap_tile_row(ty_b);
            }
        });
        return;
    }

    const unsigned T = (pixel_bytes >= 16) ? 16u : (pixel_bytes >= 4) ? 32u : 64u;
    const size_t total_bytes = pixels.size() * sizeof(Sample);
    if (total_bytes < inplace_threshold_bytes || w < T || h < T) {
        std::vector<Sample> out(pixels.size());
        constexpr unsigned kTile = 32u;
        const unsigned tile_rows = (h + kTile - 1u) / kTile;
        hdr_parallel_pixels(tile_rows, hdr_pixel_jobs(size_t(w) * h), [&](size_t begin, size_t end, unsigned) {
            for (unsigned ty = unsigned(begin); ty < end; ++ty) {
                const unsigned y0 = ty * kTile;
                const unsigned y1 = std::min(y0 + kTile, h);
                for (unsigned x0 = 0; x0 < w; x0 += kTile) {
                    const unsigned x1 = std::min(x0 + kTile, w);
                    for (unsigned y = y0; y < y1; ++y) {
                        for (unsigned x = x0; x < x1; ++x) {
                            std::memcpy(out.data() + (size_t(x) * h + y) * spp,
                                        pixels.data() + (size_t(y) * w + x) * spp,
                                        pixel_bytes);
                        }
                    }
                }
            }
        });
        std::swap(width, height);
        pixels.swap(out);
        return;
    }

    // Rectangular 3-step tiled in-place transpose with remainder strip handling.
    const unsigned Wb = w / T;
    const unsigned rw = w % T;
    const unsigned w_main = Wb * T;
    const unsigned Hb = h / T;
    const unsigned rh = h % T;
    const unsigned h_main = Hb * T;
    const size_t num_blocks = size_t(Hb) * Wb;
    const unsigned jobs = hdr_pixel_jobs(size_t(w_main) * h_main);

    const size_t stride1 = size_t(T) * w_main * spp;
    const size_t stride3 = size_t(T) * h_main * spp;
    const size_t block_samples = size_t(T) * T * spp;
    const size_t block_bytes = block_samples * sizeof(Sample);
    const size_t worker_stride = std::max({stride1, stride3, block_samples});

    // Pre-allocate all auxiliary storage before mutating `pixels`.
    std::vector<Sample> right_strip(rw ? size_t(rw) * h * spp : 0);
    std::vector<Sample> bottom_strip(rh ? size_t(w_main) * rh * spp : 0);
    std::vector<uint64_t> visited((num_blocks + 63u) / 64u, 0);
    std::vector<Sample> scratch(size_t(jobs) * worker_stride);

    // Precompute cycle leaders on block indices before touching pixel data.
    std::vector<size_t> cycles;
    if (Hb != Wb) {
        auto is_visited = [&](size_t idx) -> bool { return (visited[idx >> 6] >> (idx & 63)) & 1ull; };
        auto set_visited = [&](size_t idx) { visited[idx >> 6] |= (1ull << (idx & 63)); };
        for (size_t start = 0; start < num_blocks; ++start) {
            if (is_visited(start)) continue;
            size_t cur = start;
            size_t next = (cur % Wb) * Hb + (cur / Wb);
            if (next == start) {
                set_visited(start);
                continue;
            }
            cycles.push_back(start);
            while (!is_visited(cur)) {
                set_visited(cur);
                cur = (cur % Wb) * Hb + (cur / Wb);
            }
        }
    }

    Sample* const data = pixels.data();

    // Save right remainder columns [w_main, w) transposed into `right_strip`.
    if (rw > 0) {
        for (unsigned y = 0; y < h; ++y) {
            const Sample* src_row = data + (size_t(y) * w + w_main) * spp;
            for (unsigned x_off = 0; x_off < rw; ++x_off) {
                std::memcpy(right_strip.data() + (size_t(x_off) * h + y) * spp,
                            src_row + size_t(x_off) * spp,
                            pixel_bytes);
            }
        }
    }

    // Save bottom remainder rows [h_main, h) for columns [0, w_main) transposed into `bottom_strip`.
    if (rh > 0) {
        for (unsigned y_off = 0; y_off < rh; ++y_off) {
            const Sample* src_row = data + size_t(h_main + y_off) * w * spp;
            for (unsigned x = 0; x < w_main; ++x) {
                std::memcpy(bottom_strip.data() + (size_t(x) * rh + y_off) * spp,
                            src_row + size_t(x) * spp,
                            pixel_bytes);
            }
        }
    }

    // Compact main (h_main x w_main) rows to the front of the buffer.
    if (rw > 0) {
        const size_t main_row_bytes = size_t(w_main) * pixel_bytes;
        for (unsigned y = 1; y < h_main; ++y) {
            std::memmove(data + size_t(y) * w_main * spp,
                         data + size_t(y) * w * spp,
                         main_row_bytes);
        }
    }

    // Step 1: Gather each tile row and transpose inside each T x T block.
    hdr_parallel_pixels(Hb, jobs, [&](size_t begin, size_t end, unsigned job) {
        Sample* const buf = scratch.data() + size_t(job) * worker_stride;
        for (unsigned ty = unsigned(begin); ty < end; ++ty) {
            Sample* const row_base = data + size_t(ty) * stride1;
            for (unsigned ly = 0; ly < T; ++ly) {
                const Sample* src_line = row_base + size_t(ly) * w_main * spp;
                for (unsigned tx = 0; tx < Wb; ++tx) {
                    const size_t dst_block = size_t(tx) * T;
                    const Sample* src_seg = src_line + dst_block * spp;
                    for (unsigned lx = 0; lx < T; ++lx) {
                        std::memcpy(buf + ((dst_block + lx) * T + ly) * spp,
                                    src_seg + size_t(lx) * spp,
                                    pixel_bytes);
                    }
                }
            }
            std::memcpy(row_base, buf, stride1 * sizeof(Sample));
        }
    });

    // Step 2: Transpose the Hb x Wb grid of contiguous T x T macro-blocks in-place.
    if (Hb == Wb) {
        const unsigned pair_rows = (Hb + 1u) / 2u;
        hdr_parallel_pixels(pair_rows, jobs, [&](size_t begin, size_t end, unsigned job) {
            Sample* const tmp = scratch.data() + size_t(job) * worker_stride;
            auto swap_row = [&](unsigned ty) {
                for (unsigned tx = ty + 1; tx < Wb; ++tx) {
                    Sample* a = data + (size_t(ty) * Wb + tx) * block_samples;
                    Sample* b = data + (size_t(tx) * Hb + ty) * block_samples;
                    std::memcpy(tmp, a, block_bytes);
                    std::memcpy(a, b, block_bytes);
                    std::memcpy(b, tmp, block_bytes);
                }
            };
            for (size_t r = begin; r < end; ++r) {
                const unsigned ty_a = unsigned(r);
                swap_row(ty_a);
                const unsigned ty_b = Hb - 1u - ty_a;
                if (ty_b != ty_a) swap_row(ty_b);
            }
        });
    } else if (!cycles.empty()) {
        hdr_parallel_pixels(cycles.size(), jobs, [&](size_t begin, size_t end, unsigned job) {
            Sample* const tmp = scratch.data() + size_t(job) * worker_stride;
            for (size_t i = begin; i < end; ++i) {
                const size_t start = cycles[i];
                std::memcpy(tmp, data + start * block_samples, block_bytes);
                size_t cur = start;
                for (;;) {
                    const size_t prev = (cur % Hb) * Wb + (cur / Hb);
                    if (prev == start) break;
                    std::memcpy(data + cur * block_samples, data + prev * block_samples, block_bytes);
                    cur = prev;
                }
                std::memcpy(data + cur * block_samples, tmp, block_bytes);
            }
        });
    }

    // Step 3: Scatter each output tile row from [Wb, Hb, T, T] to [Wb, T, Hb, T].
    hdr_parallel_pixels(Wb, jobs, [&](size_t begin, size_t end, unsigned job) {
        Sample* const buf = scratch.data() + size_t(job) * worker_stride;
        const size_t seg_bytes = size_t(T) * pixel_bytes;
        for (unsigned tx = unsigned(begin); tx < end; ++tx) {
            Sample* const out_base = data + size_t(tx) * stride3;
            for (unsigned ty = 0; ty < Hb; ++ty) {
                const size_t dst_col = size_t(ty) * T;
                const Sample* src_block = out_base + dst_col * T * spp;
                for (unsigned lx = 0; lx < T; ++lx) {
                    std::memcpy(buf + (size_t(lx) * h_main + dst_col) * spp,
                                src_block + size_t(lx) * T * spp,
                                seg_bytes);
                }
            }
            std::memcpy(out_base, buf, stride3 * sizeof(Sample));
        }
    });

    // Restore bottom remainder strip into the trailing columns of rows [0, w_main).
    if (rh > 0) {
        const size_t main_row_bytes = size_t(h_main) * pixel_bytes;
        const size_t rem_bytes = size_t(rh) * pixel_bytes;
        for (unsigned row = w_main; row-- > 0;) {
            Sample* dst_row = data + size_t(row) * h * spp;
            std::memmove(dst_row, data + size_t(row) * h_main * spp, main_row_bytes);
            std::memcpy(dst_row + size_t(h_main) * spp,
                        bottom_strip.data() + size_t(row) * rh * spp,
                        rem_bytes);
        }
    }

    // Restore right remainder strip into trailing rows [w_main, w).
    if (rw > 0) {
        std::memcpy(data + size_t(w_main) * h * spp,
                    right_strip.data(),
                    right_strip.size() * sizeof(Sample));
    }

    std::swap(width, height);
}

template<class Sample>
void orient_image(std::vector<Sample>& pixels, unsigned& width, unsigned& height,
                  unsigned orientation, unsigned samples_per_pixel = 4) {
    if (pixels.empty() || orientation == 1) return;
    switch (orientation) {
    case 2:
        flip_image(pixels, width, height, true, false, samples_per_pixel);
        return;
    case 3:
        flip_image(pixels, width, height, true, true, samples_per_pixel);
        return;
    case 4:
        flip_image(pixels, width, height, false, true, samples_per_pixel);
        return;
    case 5:
        transpose_image_inplace(pixels, width, height, samples_per_pixel);
        return;
    case 6:
        flip_image(pixels, width, height, false, true, samples_per_pixel);
        transpose_image_inplace(pixels, width, height, samples_per_pixel);
        return;
    case 7:
        flip_image(pixels, width, height, true, true, samples_per_pixel);
        transpose_image_inplace(pixels, width, height, samples_per_pixel);
        return;
    case 8:
        transpose_image_inplace(pixels, width, height, samples_per_pixel);
        flip_image(pixels, width, height, false, true, samples_per_pixel);
        return;
    default:
        return;
    }
}
