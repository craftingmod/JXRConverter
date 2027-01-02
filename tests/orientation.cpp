#include "image_orientation.h"
#include "area_filter.h"
#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <vector>

namespace {

template<class Sample>
void orient_reference(std::vector<Sample>& pixels, unsigned& width, unsigned& height,
                      unsigned orientation, unsigned spp) {
    if (pixels.empty() || orientation == 1) return;
    const unsigned w = width, h = height;
    const unsigned dw = orientation >= 5 ? h : w;
    const unsigned dh = orientation >= 5 ? w : h;
    std::vector<Sample> out(pixels.size());
    for (unsigned y = 0; y < h; ++y) {
        for (unsigned x = 0; x < w; ++x) {
            unsigned dx = x, dy = y;
            switch (orientation) {
            case 2: dx = w - 1 - x; break;
            case 3: dx = w - 1 - x; dy = h - 1 - y; break;
            case 4: dy = h - 1 - y; break;
            case 5: dx = y; dy = x; break;
            case 6: dx = h - 1 - y; dy = x; break;
            case 7: dx = h - 1 - y; dy = w - 1 - x; break;
            case 8: dx = y; dy = w - 1 - x; break;
            }
            std::memcpy(out.data() + (size_t(dy) * dw + dx) * spp,
                        pixels.data() + (size_t(y) * w + x) * spp,
                        size_t(spp) * sizeof(Sample));
        }
    }
    width = dw;
    height = dh;
    pixels.swap(out);
}

template<class Sample>
std::vector<Sample> make_pattern(unsigned w, unsigned h, unsigned spp) {
    std::vector<Sample> buf(size_t(w) * h * spp);
    uint64_t state = uint64_t(w) * 1315423911ull ^ uint64_t(h) * 2654435761ull ^ uint64_t(spp) * 97ull;
    for (size_t i = 0; i < buf.size(); ++i) {
        state = state * 6364136223846793005ull + 1442695040888963407ull;
        buf[i] = static_cast<Sample>(state >> 33);
    }
    return buf;
}

template<class Sample>
void test_case(unsigned w, unsigned h, unsigned spp) {
    const auto src = make_pattern<Sample>(w, h, spp);
    // Test forced in-place transpose directly.
    {
        auto got = src;
        auto expected = src;
        unsigned gw = w, gh = h, ew = w, eh = h;
        transpose_image_inplace(got, gw, gh, spp, 0);
        orient_reference(expected, ew, eh, 5, spp);
        assert(gw == ew && gh == eh);
        assert(std::memcmp(got.data(), expected.data(), got.size() * sizeof(Sample)) == 0);
    }
    // Test all 8 orientations via orient_image.
    for (unsigned o = 1; o <= 8; ++o) {
        auto got = src;
        auto expected = src;
        unsigned gw = w, gh = h, ew = w, eh = h;
        orient_image(got, gw, gh, o, spp);
        orient_reference(expected, ew, eh, o, spp);
        assert(gw == ew && gh == eh);
        assert(std::memcmp(got.data(), expected.data(), got.size() * sizeof(Sample)) == 0);
    }
}

void test_compose_orientation() {
    const unsigned w = 37, h = 23, spp = 4;
    const auto src = make_pattern<uint8_t>(w, h, spp);
    for (unsigned a = 1; a <= 8; ++a) {
        for (unsigned b = 1; b <= 8; ++b) {
            auto seq = src;
            unsigned sw = w, sh = h;
            orient_reference(seq, sw, sh, a, spp);
            orient_reference(seq, sw, sh, b, spp);

            const unsigned c = compose_orientation(a, b);
            auto comp = src;
            unsigned cw = w, ch = h;
            orient_reference(comp, cw, ch, c, spp);

            assert(sw == cw && sh == ch);
            assert(std::memcmp(seq.data(), comp.data(), seq.size()) == 0);
        }
    }
}

void test_streaming_area_resizer() {
    const struct { unsigned sw, sh, dw, dh, strip; } cases[] = {
        {65, 43, 17, 11, 3},
        {100, 80, 33, 27, 7},
        {128, 96, 128, 48, 16},
        {300, 210, 64, 45, 19},
    };
    for (const auto& tc : cases) {
        std::vector<float> src(size_t(tc.sw) * tc.sh * 4);
        uint64_t state = uint64_t(tc.sw) * 7919ull ^ uint64_t(tc.sh) * 104729ull;
        for (size_t i = 0; i < size_t(tc.sw) * tc.sh; ++i) {
            for (unsigned c = 0; c < 4; ++c) {
                state = state * 6364136223846793005ull + 1442695040888963407ull;
                const float v = float(double(state >> 40) / double(1ull << 24));
                src[i * 4 + c] = (c == 3) ? (0.1f + 0.9f * v) : (v * 4.f);
            }
        }
        LinearAreaFilter ref(tc.sw, tc.sh, tc.dw, tc.dh, 1.f);
        for (unsigned y = 0; y < tc.sh; ++y) {
            ref.add(0, y, tc.sw, src.data() + size_t(y) * tc.sw * 4);
        }
        std::vector<float> expected;
        ref.finish(expected);

        StreamingAreaResizer resizer(tc.sw, tc.sh, tc.dw, tc.dh);
        auto read_src = [&](unsigned y0, unsigned rows, std::vector<float>& out) {
            out.assign(src.data() + size_t(y0) * tc.sw * 4,
                       src.data() + size_t(y0 + rows) * tc.sw * 4);
            return true;
        };
        std::vector<float> got(size_t(tc.dw) * tc.dh * 4);
        std::vector<float> chunk;
        for (unsigned y0 = 0; y0 < tc.dh; y0 += tc.strip) {
            const unsigned rows = std::min(tc.strip, tc.dh - y0);
            assert(resizer.read_strip(y0, rows, chunk, read_src));
            std::copy(chunk.begin(), chunk.end(), got.begin() + size_t(y0) * tc.dw * 4);
        }
        float max_diff = 0.f;
        for (size_t i = 0; i < got.size(); ++i) {
            max_diff = std::max(max_diff, std::abs(got[i] - expected[i]));
        }
        assert(max_diff < 1e-5f);
    }
}

} // namespace

int main() {
    const std::pair<unsigned, unsigned> dims[] = {
        {1, 1}, {1, 17}, {17, 1}, {16, 16}, {33, 33},
        {64, 48}, {48, 64}, {65, 43}, {128, 96}, {129, 97},
    };
    for (const auto& [w, h] : dims) {
        for (unsigned spp : {1u, 3u, 4u, 8u, 16u}) {
            test_case<uint8_t>(w, h, spp);
        }
        test_case<uint16_t>(w, h, 4);
        test_case<float>(w, h, 4);
    }
    test_compose_orientation();
    test_streaming_area_resizer();
    std::cout << "orientation tests passed\n";
    return 0;
}
