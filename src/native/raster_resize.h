#pragma once
#include "area_filter.h"
#include "regular_decode.h"

struct RasterTransform {
    skcms_ICCProfile source{}, destination{};
    void prepare(const RegularImage&, uhdr_color_gamut_t&);
    void convert(const RegularImage&, size_t offset, size_t count, std::vector<float>&, uhdr_color_gamut_t&) const;
};

// Owned by the caller across libjpeg/libpng's setjmp boundaries.
struct RasterResize {
    unsigned edge;
    uhdr_color_gamut_t& gamut;
    std::unique_ptr<LinearAreaFilter> filter;
    std::vector<float> row;

    RasterTransform transform;

    RasterResize(unsigned limit, uhdr_color_gamut_t& cg) : edge(limit), gamut(cg) {}
    bool start(const RegularImage& image) {
        filter = LinearAreaFilter::create(image.width, image.height, edge);
        if (filter) transform.prepare(image, gamut);
        return bool(filter);
    }
    void add(const RegularImage& image, unsigned y, size_t offset = 0);
};

RegularImage decode_jpeg_rows(const uint8_t*, size_t, bool metadata_only, bool native_color,
                              RasterResize*, unsigned max_edge=0);
