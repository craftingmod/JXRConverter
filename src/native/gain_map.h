#pragma once
#include "codec_api.h"
#include <avif/avif.h>
#include <memory>

// Decode just the gain image to normalized RGB F32 codes. These are gain data,
// not colors: neither CICP/ICC transfer functions nor gain gamma are applied.
// The native resolution is retained, including monochrome replicated to RGB.
bool decode_gain_map_f32(const avifGainMap*,std::vector<float>& rgb,unsigned& width,unsigned& height);

// Reconstruct the highest-headroom rendition directly in linear RGBA F32.
// 1.0 = 203 nits. Optional SDR receives the lowest-headroom rendition in the
// same output gamut. Resampling, gain gamma, offsets and color conversion are
// applied in float; there is no intermediate PQ encoding or half-float raster.
// gain_codes optionally supplies unquantized native-resolution ISO RGB codes
// (for Apple HEIF's nonlinear gain conversion), replacing the integer map.
bool reconstruct_gain_map_f32(const avifImage*,std::vector<float>& rgba,uhdr_color_gamut_t& gamut,
                              std::vector<float>* sdr=nullptr,const std::vector<float>* gain_codes=nullptr);

bool reconstruct_gain_map_f32(avifImage*,std::vector<float>& rgba,uhdr_color_gamut_t& gamut,
                              std::vector<float>* sdr,const std::vector<float>* gain_codes,
                              bool release_source_planes);

bool reconstruct_gain_map_f32(avifImage*,std::vector<float>& rgba,uhdr_color_gamut_t& gamut,
                              std::vector<uint16_t>* sdr_f16,const std::vector<float>* gain_codes,
                              bool release_source_planes);

// Reconstruct from an already-linearized RGBA F32 base in base_gamut (1.0 = 203 nits).
// gain->image may be null; gain_codes supplies native-resolution RGB gain codes in [0, 1].
bool reconstruct_gain_map_linear_f32(std::vector<float>& base_linear,unsigned w,unsigned h,
                                     uhdr_color_gamut_t base_gamut,const avifGainMap* gain,
                                     const std::vector<float>& gain_codes,unsigned gw,unsigned gh,
                                     std::vector<float>& rgba,uhdr_color_gamut_t& gamut,
                                     std::vector<float>* sdr=nullptr);

bool reconstruct_gain_map_linear_f32(std::vector<float>& base_linear,unsigned w,unsigned h,
                                     uhdr_color_gamut_t base_gamut,const avifGainMap* gain,
                                     const std::vector<float>& gain_codes,unsigned gw,unsigned gh,
                                     std::vector<float>& rgba,uhdr_color_gamut_t& gamut,
                                     std::vector<uint16_t>* sdr_f16);

// Decode a JPEG Ultra HDR base and map into the same integer source container
// used by HEIF and AVIF. No HDR reconstruction or F16 conversion occurs here.
std::unique_ptr<avifImage,decltype(&avifImageDestroy)> decode_jpeg_gain_map(const uint8_t*,size_t,unsigned max_edge=0);

// Reusable strip-by-strip gain-map reconstructor. Keeps the source avifImage
// unexpanded and reconstructs only the requested horizontal strip in F32.
class GainMapStripReconstructor {
public:
    GainMapStripReconstructor();
    ~GainMapStripReconstructor();
    GainMapStripReconstructor(GainMapStripReconstructor&&) noexcept;
    GainMapStripReconstructor& operator=(GainMapStripReconstructor&&) noexcept;
    GainMapStripReconstructor(const GainMapStripReconstructor&) = delete;
    GainMapStripReconstructor& operator=(const GainMapStripReconstructor&) = delete;

    bool init(avifImage* image, const std::vector<float>* gain_codes = nullptr, bool release_gain_planes = false);
    bool init_plain(const avifImage* image);
    bool init_jpeg(const uint8_t* data, size_t size, std::vector<uint8_t>* out_exif = nullptr);
    bool init_jxl(const uint8_t* data, size_t size, std::vector<uint8_t>* out_exif = nullptr);
    unsigned width() const;
    unsigned height() const;
    bool is_opaque() const;
    uhdr_color_gamut_t gamut() const;
    bool reconstruct_strip(unsigned y0, unsigned rows, std::vector<float>& hdr_strip, std::vector<float>* sdr_strip) const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
