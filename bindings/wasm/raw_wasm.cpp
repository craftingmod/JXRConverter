#include "image_size.h"
#include "jxrc/converter.hpp"
#include <libraw/libraw.h>
#include <emscripten/emscripten.h>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

// Single-threaded standalone LibRaw Wasm module (LGPL-2.1-only).
// Decodes camera RAW files into either an embedded JPEG thumbnail or a linear
// float32 PFM image that jxrc.wasm consumes via its existing PFM decoder.
bool raw_jpeg_thumbnail(const uint8_t*, size_t, std::vector<uint8_t>&);
int decode_raw_f32(const uint8_t*, size_t, const jxrc::RawControls&, bool, unsigned,
                   std::vector<float>&, std::vector<float>&, unsigned&, unsigned&, int&);

bool export_pixels_keep_sdr() { return false; }
unsigned jxrc_thread_budget() { return 1; }
void jxrc_set_thread_budget(unsigned) {}
void jxrc_parallel_for(size_t pixels, unsigned,
                       void (*fn)(void*, size_t, size_t, unsigned), void* ctx) {
    if (fn) fn(ctx, 0, pixels, 0);
}

namespace {
char* dup_string(const std::string& s) {
    char* out = static_cast<char*>(std::malloc(s.size() + 1));
    if (!out) return nullptr;
    std::memcpy(out, s.c_str(), s.size() + 1);
    return out;
}

uint8_t* dup_bytes(const std::vector<uint8_t>& v) {
    uint8_t* out = static_cast<uint8_t*>(std::malloc(v.size()));
    if (!out) return nullptr;
    if (!v.empty()) std::memcpy(out, v.data(), v.size());
    return out;
}

void set_err(char** out_error, const char* msg) {
    if (out_error) *out_error = dup_string(msg ? msg : "RAW decode failed");
}

// Convert linear RGBA float32 (top-down) into little-endian 3-channel PFM (bottom-up).
std::vector<uint8_t> rgba_f32_to_pfm(const std::vector<float>& rgba, unsigned w, unsigned h) {
    char header[128];
    int hlen = std::snprintf(header, sizeof(header), "PF\n%u %u\n-1.0\n", w, h);
    const size_t pixels = static_cast<size_t>(w) * static_cast<size_t>(h);
    std::vector<uint8_t> out(static_cast<size_t>(hlen) + pixels * 3u * sizeof(float));
    std::memcpy(out.data(), header, static_cast<size_t>(hlen));
    uint8_t* dst = out.data() + hlen;
    for (unsigned y = 0; y < h; ++y) {
        const unsigned sy = h - 1u - y;
        for (unsigned x = 0; x < w; ++x) {
            const size_t si = (static_cast<size_t>(sy) * w + x) * 4u;
            for (unsigned c = 0; c < 3u; ++c) {
                float v = rgba[si + c];
                if (!std::isfinite(v)) v = 0.f;
                std::memcpy(dst, &v, sizeof(float));
                dst += sizeof(float);
            }
        }
    }
    return out;
}
} // namespace

extern "C" {

EMSCRIPTEN_KEEPALIVE int jxrc_raw_abi_version() { return 1; }

EMSCRIPTEN_KEEPALIVE void jxrc_raw_free(void* ptr) { std::free(ptr); }

EMSCRIPTEN_KEEPALIVE int jxrc_raw_inspect(
    const uint8_t* bytes, size_t size, char** out_meta_json, char** out_error) {
    if (out_meta_json) *out_meta_json = nullptr;
    if (out_error) *out_error = nullptr;
    if (!bytes || size == 0) {
        set_err(out_error, "Empty input");
        return 1;
    }
    auto raw = std::make_unique<LibRaw>();
    if (raw->open_buffer(bytes, size) != LIBRAW_SUCCESS) {
        set_err(out_error, "Not a supported RAW image");
        return 2;
    }
    unsigned w = raw->imgdata.sizes.width;
    unsigned h = raw->imgdata.sizes.height;
    if (raw->imgdata.sizes.flip == 5 || raw->imgdata.sizes.flip == 6) std::swap(w, h);
    if (!w || !h || !fits_working_image(w, h)) {
        set_err(out_error, "Invalid or oversized RAW dimensions");
        return 3;
    }
    const int bits = raw->get_internal_data_pointer()->unpacker_data.tiff_bps;
    char buf[256];
    std::snprintf(buf, sizeof(buf),
        "{\"width\":%u,\"height\":%u,\"bits\":%d,\"format\":\"RAW\",\"transfer\":\"Sensor\","
        "\"primaries\":\"Camera\",\"raw\":true,\"hdr\":false,\"gainmap\":false,"
        "\"animated\":false,\"wideGamut\":false}",
        w, h, bits);
    if (out_meta_json) *out_meta_json = dup_string(buf);
    return 0;
}

EMSCRIPTEN_KEEPALIVE int jxrc_raw_thumbnail(
    const uint8_t* bytes, size_t size, uint8_t** out_data, size_t* out_size, char** out_error) {
    if (out_data) *out_data = nullptr;
    if (out_size) *out_size = 0;
    if (out_error) *out_error = nullptr;
    if (!bytes || size == 0) {
        set_err(out_error, "Empty input");
        return 1;
    }
    std::vector<uint8_t> jpeg;
    if (!raw_jpeg_thumbnail(bytes, size, jpeg) || jpeg.empty()) {
        set_err(out_error, "No embedded RAW JPEG thumbnail");
        return 2;
    }
    uint8_t* buf = dup_bytes(jpeg);
    if (!buf) {
        set_err(out_error, "Out of memory");
        return 5;
    }
    if (out_data) *out_data = buf;
    else std::free(buf);
    if (out_size) *out_size = jpeg.size();
    return 0;
}

EMSCRIPTEN_KEEPALIVE int jxrc_raw_decode_pfm(
    const uint8_t* bytes, size_t size, unsigned max_edge,
    uint8_t** out_data, size_t* out_size, unsigned* out_w, unsigned* out_h, char** out_error) {
    if (out_data) *out_data = nullptr;
    if (out_size) *out_size = 0;
    if (out_w) *out_w = 0;
    if (out_h) *out_h = 0;
    if (out_error) *out_error = nullptr;
    if (!bytes || size == 0) {
        set_err(out_error, "Empty input");
        return 1;
    }
    jxrc::RawControls controls;
    std::vector<float> linear;
    std::vector<float> sdr;
    unsigned w = 0, h = 0;
    int gamut = 0;
    const int rc = decode_raw_f32(bytes, size, controls, false, max_edge, linear, sdr, w, h, gamut);
    if (rc != 0 || linear.size() < static_cast<size_t>(w) * h * 4u) {
        set_err(out_error, rc == -1 ? "Not a supported RAW image" : "RAW decode failed");
        return rc == -1 ? 2 : 3;
    }
    std::vector<uint8_t> pfm = rgba_f32_to_pfm(linear, w, h);
    uint8_t* buf = dup_bytes(pfm);
    if (!buf) {
        set_err(out_error, "Out of memory");
        return 5;
    }
    if (out_data) *out_data = buf;
    else std::free(buf);
    if (out_size) *out_size = pfm.size();
    if (out_w) *out_w = w;
    if (out_h) *out_h = h;
    return 0;
}

} // extern "C"
