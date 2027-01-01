#pragma once

#include "hdr_parallel.h"
#include <algorithm>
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
        for (size_t i = 0; i < half; ++i) {
            Sample* a = pixels.data() + i * samples_per_pixel;
            Sample* b = pixels.data() + (total - 1 - i) * samples_per_pixel;
            for (unsigned c = 0; c < samples_per_pixel; ++c) std::swap(a[c], b[c]);
        }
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
void orient_image(std::vector<Sample>& pixels, unsigned& width, unsigned& height,
                  unsigned orientation, unsigned samples_per_pixel = 4) {
    if(pixels.empty() || orientation == 1)return;
    const unsigned w=width,h=height;
    if(orientation>=5)std::swap(width,height);
    std::vector<Sample> oriented(pixels.size());
    if (orientation >= 5) {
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
                            unsigned dx = x, dy = y;
                            switch (orientation) {
                            case 5: dx = y; dy = x; break;
                            case 6: dx = h - 1 - y; dy = x; break;
                            case 7: dx = h - 1 - y; dy = w - 1 - x; break;
                            case 8: dx = y; dy = w - 1 - x; break;
                            }
                            std::copy_n(pixels.data() + (size_t(y) * w + x) * samples_per_pixel, samples_per_pixel,
                                        oriented.data() + (size_t(dy) * width + dx) * samples_per_pixel);
                        }
                    }
                }
            }
        });
    } else {
        hdr_parallel_pixels(h,hdr_pixel_jobs(size_t(w)*h),[&](size_t begin,size_t end,unsigned) {
            for(unsigned y=begin;y<end;++y)for(unsigned x=0;x<w;++x) {
                unsigned dx=x,dy=y;
                switch(orientation) {
                case 2:dx=w-1-x;break;
                case 3:dx=w-1-x;dy=h-1-y;break;
                case 4:dy=h-1-y;break;
                }
                std::copy_n(pixels.data()+(size_t(y)*w+x)*samples_per_pixel,samples_per_pixel,
                            oriented.data()+(size_t(dy)*width+dx)*samples_per_pixel);
            }
        });
    }
    pixels.swap(oriented);
}
