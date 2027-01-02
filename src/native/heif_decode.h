#pragma once
#include "regular_decode.h"
#include <avif/avif.h>
#include <memory>

struct HeifGainMetadata {
    float min_boost[3]{1.f, 1.f, 1.f};
    float max_boost[3]{1.f, 1.f, 1.f};
    float gamma[3]{1.f, 1.f, 1.f};
    float offset_sdr[3]{0.f, 0.f, 0.f};
    float offset_hdr[3]{0.f, 0.f, 0.f};
    float hdr_capacity_min = 1.f;
    float hdr_capacity_max = 1.f;
    bool use_base_cg = true;
    bool base_is_hdr = false;
    bool has_values = false;
};

struct HeifSource {
    RegularImage base, gain;
    // Apple gain samples need a nonlinear conversion to ISO codes. Keep its
    // unquantized result for F32 reconstruction; integer gain is for exports.
    std::vector<float> gain_codes;
    float max_boost = 1, display_ratio = 1;
    // Optional full gain-map metadata (e.g. Adobe hdrgm XMP on Samsung HEIC).
    HeifGainMetadata gain_metadata;
    const uint8_t* encoded_gain = nullptr; // Borrowed from the input buffer.
    size_t encoded_gain_size = 0;
};
bool is_heif_input(const uint8_t*, size_t);
jxrc::ImageInfo inspect_heif(const uint8_t*, size_t);
HeifSource decode_heif(const uint8_t*, size_t, unsigned preview_edge = 0, bool keep_gain_codes = true);
// Fast native YCbCr path into avifImage to avoid RGBA/YUV444 triple buffering.
// Returns nullptr if the HEIC base image should fall back to decode_heif().
std::unique_ptr<avifImage,decltype(&avifImageDestroy)> decode_heif_avif_native(const uint8_t*,size_t,unsigned preview_edge = 0, const uint8_t** original_map = nullptr, size_t* original_map_size = nullptr,std::vector<float>* gain_codes = nullptr);
// Lossless RGB packing for the shared source-export and float32 render paths.
std::unique_ptr<avifImage,decltype(&avifImageDestroy)> decode_heif_avif(const uint8_t*,size_t,unsigned preview_edge = 0, const uint8_t** original_map = nullptr, size_t* original_map_size = nullptr,std::vector<float>* gain_codes = nullptr);
float apple_gainmap_headroom(const std::vector<uint8_t>& tiff);
