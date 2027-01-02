#pragma once
#include "hdr_encode.h"
#include "jxrc/converter.hpp"

// Private interfaces between the portable pipeline and extracted codecs.
inline constexpr int kWebpSourceTarget = 4;
int convert_source(const uint8_t*,size_t,int,int,const char*,StillEncodeQuality,bool,int*);
int decode_jxl_to_linear_f16(const uint8_t*,size_t,std::vector<uint16_t>&,unsigned&,unsigned&,uhdr_color_gamut_t*,bool*,int*,bool,unsigned,bool,std::vector<uint8_t>*,int*);
int decode_avif_to_linear_f16(const uint8_t*,size_t,std::vector<uint16_t>&,unsigned&,unsigned&,int*,int*,uhdr_color_gamut_t*,unsigned,std::vector<uint8_t>*);
int decode_jxr_memory(const uint8_t*,size_t,std::vector<uint16_t>&,unsigned&,unsigned&,uhdr_color_gamut_t*,unsigned thumbnail_edge = 0);
int encode_still_export(const uint8_t*,size_t,unsigned,unsigned,bool,int,int,bool,const char*,size_t,StillEncodeQuality,bool);
bool is_raw_tiff(const uint8_t*,size_t);
bool raw_jpeg_thumbnail(const uint8_t*,size_t,std::vector<uint8_t>&);
int decode_raw(const uint8_t*,size_t,const jxrc::RawControls&,bool,unsigned,std::vector<uint8_t>&,unsigned&,unsigned&,int&);
struct avifGainMap;
int transcode_jpeg(const uint8_t*,size_t,const char*,bool,int effort,bool progressive = false,const std::vector<uint8_t>* gain_map_box = nullptr,bool progressive_dc = true,bool progressive_ac = true,bool fallback = false);
int build_jxl_gain_map_box_lossless(const avifGainMap*,const uint8_t*,unsigned,unsigned,unsigned,bool,int,int,std::vector<uint8_t>&);
int transcode_jpeg_gain_map(const uint8_t*,size_t,const char*,bool,int effort,bool progressive,int* out_info,bool progressive_dc = true,bool progressive_ac = true,bool fallback = false);
bool normalize_jpeg_coefficients(const uint8_t*,size_t,std::vector<uint8_t>&);
int reconstruct_jxl_to_jpeg(const uint8_t*,size_t,const char*,StillEncodeQuality,bool,int* out_info);
std::vector<uint8_t> source_jpeg_icc(const uint8_t*,size_t);
unsigned jxl_exif_orientation(const uint8_t*,size_t,std::vector<uint8_t>* = nullptr);
int source_orientation(const uint8_t*,size_t,int,std::vector<uint8_t>*);
void normalize_exif(std::vector<uint8_t>&);
void scale_rgba_f16_max_edge(std::vector<uint16_t>&,unsigned&,unsigned&,unsigned);
void scale_rgba_f32_max_edge(std::vector<float>&,unsigned&,unsigned&,unsigned);
void scale_rgba_f16_to(std::vector<uint16_t>&,unsigned&,unsigned&,unsigned,unsigned);
void scale_rgba_f32_to(std::vector<float>&,unsigned&,unsigned&,unsigned,unsigned);
void scale_rgba_f16_to(const uint16_t* src,unsigned sw,unsigned sh,unsigned nw,unsigned nh,std::vector<uint16_t>& dst);
void scale_rgba_f32_to(const float* src,unsigned sw,unsigned sh,unsigned nw,unsigned nh,std::vector<float>& dst);
int encode_still_export_f32(const float*,unsigned,unsigned,int,int,const char*,StillEncodeQuality,const float* sdr_base = nullptr,const uint16_t* sdr_base_f16 = nullptr,std::vector<uint16_t>* mutable_sdr_base_f16 = nullptr);
// Linear input and output in the encoder gamut, with 1.0 representing 203 nits.
std::vector<float> tone_map_mpcvr_base(std::vector<float>,uhdr_color_gamut_t,double source_peak_nits);
int encode_webp_f32(unsigned,unsigned,const float*,uhdr_color_gamut_t,const char*,StillEncodeQuality);
int encode_png_f32(unsigned,unsigned,const float*,uhdr_color_gamut_t,int,int,const char*,StillEncodeQuality);
struct avifImage;
struct avifGainMap;
struct avifRGBImage;
struct ContentLightLevels;
bool complete_avif_color_metadata(avifImage*,const avifRGBImage* = nullptr,bool preserve_hdr_metadata = false,ContentLightLevels* measured = nullptr);


jxrc::ImageInfo inspect_jxr(const uint8_t*,size_t);

int decode_jxl_to_linear_f32(const uint8_t*,size_t,std::vector<float>&,unsigned&,unsigned&,uhdr_color_gamut_t*,bool*,int*,bool,std::vector<uint8_t>*,std::vector<float>* sdr = nullptr,unsigned max_edge_hint = 0);
int decode_jxl_to_linear_f32(const uint8_t*,size_t,std::vector<float>&,unsigned&,unsigned&,uhdr_color_gamut_t*,bool*,int*,bool,std::vector<uint8_t>*,std::vector<uint16_t>* sdr_f16,unsigned max_edge_hint = 0);
bool has_jxl_gain_map(const uint8_t*,size_t);
int decode_jxl_base_to_linear_f32(const uint8_t*,size_t,std::vector<float>&,unsigned&,unsigned&,uhdr_color_gamut_t*,std::vector<uint8_t>* = nullptr);
bool decode_jxl_gain_map_for_export(const uint8_t*,size_t,avifGainMap*,std::vector<float>&,unsigned&,unsigned&,unsigned&,bool&,int);
int decode_avif_to_linear_f32(const uint8_t*,size_t,std::vector<float>&,unsigned&,unsigned&,int*,int*,uhdr_color_gamut_t*,std::vector<uint8_t>*,std::vector<float>* sdr = nullptr,unsigned max_edge_hint = 0);
int decode_avif_to_linear_f32(const uint8_t*,size_t,std::vector<float>&,unsigned&,unsigned&,int*,int*,uhdr_color_gamut_t*,std::vector<uint8_t>*,std::vector<uint16_t>* sdr_f16,unsigned max_edge_hint = 0);
int decode_jxr_f32(const uint8_t*,size_t,std::vector<float>&,unsigned&,unsigned&,uhdr_color_gamut_t*,bool to_bt2020 = false,unsigned max_edge_hint = 0);
int decode_raw_f32(const uint8_t*,size_t,const jxrc::RawControls&,bool,unsigned,std::vector<float>&,std::vector<float>&,unsigned&,unsigned&,int&);

// Full-range, straight-alpha integer RGB to the same HDR working values as AVIF.
void cicp_rgb_to_linear(const uint8_t*,size_t,unsigned,unsigned,unsigned,std::vector<float>&,uhdr_color_gamut_t&,unsigned channels=4);
void cicp_rgb_to_linear(const uint8_t*,size_t,unsigned,unsigned,unsigned,std::vector<uint16_t>&,uhdr_color_gamut_t&);

bool decode_jxr_scrgb(const uint8_t*,size_t,std::vector<float>&,unsigned&,unsigned&,bool&);
bool is_scrgb_jxl(const uint8_t*,size_t);

bool is_integer_jxl(const uint8_t*,size_t);

int decode_heif_to_linear_f32(const uint8_t*,size_t,std::vector<float>&,unsigned&,unsigned&,uhdr_color_gamut_t*,std::vector<uint8_t>*,std::vector<float>* sdr = nullptr,unsigned max_edge_hint = 0);
int decode_heif_to_linear_f32(const uint8_t*,size_t,std::vector<float>&,unsigned&,unsigned&,uhdr_color_gamut_t*,std::vector<uint8_t>*,std::vector<uint16_t>* sdr_f16,unsigned max_edge_hint = 0);
int decode_heif_to_linear_f16(const uint8_t*,size_t,std::vector<uint16_t>&,unsigned&,unsigned&,uhdr_color_gamut_t*,unsigned);

// Decode only the stored base of gain-map sources (kind: JPEG=0, AVIF=1, HEIF=7).
int decode_gain_map_base_f32(const uint8_t*,size_t,int,std::vector<float>&,unsigned&,unsigned&,uhdr_color_gamut_t*,std::vector<uint8_t>*);
