#include "still_gamma.h"
#include "codec_api.h"
#include "output_file.h"
#include "image_size.h"
#include "image_orientation.h"
// Derived from LocalViewer; see NOTICE and COPYING. Android entry points removed.
#include "hdr_encode.h"
#include "jxl_xyb_profile.h"
#include "hdr_parallel.h"
#include "render_analysis.h"


#include <algorithm>
#include <array>
#include <cstdio>
#include <cstring>
#include <functional>
#include <limits>
#include <memory>
#include <thread>
#include <type_traits>
#include <jxl/encode_cxx.h>
#include <jxl/gain_map.h>
#include <ultrahdr/gainmapmetadata.h>
#include <avif/avif.h>
#include <jxl/thread_parallel_runner_cxx.h>

namespace {
struct JxlFileCloser {
    void operator()(FILE* file) const { fclose(file); }
};
}

static int write_jxl_output(JxlEncoder* encoder, const char* path, std::vector<uint8_t>* codestream = nullptr) {
    if (!codestream) codestream = active_memory_output();
    std::unique_ptr<FILE, JxlFileCloser> file((path && !codestream) ? open_output_file(path) : nullptr);
    if (!file && !codestream) return -65;
    // Stream encoded bytes directly to disk; no second complete compressed file.
    std::array<uint8_t, 65536> output{};
    for (;;) {
        uint8_t* next = output.data();
        size_t available = output.size();
        const auto status = JxlEncoderProcessOutput(encoder, &next, &available);
        const size_t count = output.size() - available;
        if (codestream) codestream->insert(codestream->end(), output.data(), next);
        else if (count && fwrite(output.data(), 1, count, file.get()) != count) return -66;
        if (status == JXL_ENC_SUCCESS) break;
        if (status != JXL_ENC_NEED_MORE_OUTPUT) return -67;
    }
    return !file || fflush(file.get()) == 0 ? 0 : -66;
}

// Borrow source pixels, but let the encoder discard temporary quantized
// frames as soon as libjxl has copied them.
struct JxlPixels {
    const void* data;
    std::function<void()> release;

    JxlPixels(const void* source) : data(source) {}
    template<class T>
    explicit JxlPixels(std::vector<T>& scratch) : data(scratch.data()),
        release([&scratch] { std::vector<T>().swap(scratch); }) {}
};

template<class Sample>
static bool all_alpha_opaque(const Sample* rgba, size_t pixels) {
    std::array<uint8_t, 8> flags{};
    flags.fill(1);
    const unsigned jobs = hdr_pixel_jobs(pixels);
    hdr_parallel_pixels(pixels, jobs, [&](size_t begin, size_t end, unsigned job) {
        for (size_t i = begin; i < end; ++i) {
            float a;
            if constexpr (std::is_same_v<Sample, uint16_t>) a = half_to_float(rgba[i * 4 + 3]);
            else a = rgba[i * 4 + 3];
            if (!std::isfinite(a) || a < 1.f) {
                flags[job] = 0;
                return;
            }
        }
    });
    for (unsigned job = 0; job < jobs; ++job) {
        if (!flags[job]) return false;
    }
    return true;
}

static int encode_jxl_pixels(unsigned w, unsigned h, JxlPixels frame_pixels, uhdr_color_gamut_t cg,
                             const char* path, StillEncodeQuality quality, JxlDataType type,
                             JxlTransferFunction transfer, float intensity, const StillSourceColor* source = nullptr,
                             std::vector<uint8_t>* gain_map_box = nullptr,
                             std::vector<uint8_t>* codestream = nullptr,
                             jxrc::GainMapJxlMode gain_jxl_mode = jxrc::GainMapJxlMode::automatic,
                             bool skip_alpha = false) {
    const auto* rgba=frame_pixels.data;
    const size_t pixels = static_cast<size_t>(w) * h;
    if (!rgba || (!path && !codestream && !active_memory_output()) || !pixels) return -60;
    const unsigned input_channels = source ? source->channels : (skip_alpha ? 3u : 4u);
    const bool cmyk = source && source->cmyk;
    const bool alpha = !skip_alpha && !cmyk && !quality.remove_alpha && (input_channels == 2 || input_channels == 4);
    const bool gray = input_channels <= 2 || (source && source->gray) || (source && source->icc_size >= 20 && !std::memcmp(source->icc + 16, "GRAY", 4));
    auto encoder = JxlEncoderMake(nullptr);
    const unsigned threads = hdr_pixel_jobs(pixels);
    auto runner = JxlThreadParallelRunnerMake(nullptr, threads);
    if (!encoder || !runner || JxlEncoderSetParallelRunner(encoder.get(), JxlThreadParallelRunner, runner.get()) != JXL_ENC_SUCCESS) return -61;
    JxlBasicInfo info;
    JxlEncoderInitBasicInfo(&info);
    info.xsize = w;
    info.ysize = h;
    info.bits_per_sample = source ? source->bits : type == JXL_TYPE_UINT8 ? 8 : type == JXL_TYPE_FLOAT ? 32 : 16;
    if (source) info.orientation = static_cast<JxlOrientation>(source->orientation);
    info.exponent_bits_per_sample = source ? source->exponent_bits : type == JXL_TYPE_FLOAT ? 8 : type == JXL_TYPE_FLOAT16 ? 5 : 0;
    info.num_color_channels = gray ? 1 : 3;
    info.num_extra_channels = alpha || cmyk ? 1 : 0;
    info.alpha_bits = alpha ? info.bits_per_sample : 0;
    info.alpha_exponent_bits = alpha ? info.exponent_bits_per_sample : 0;
    info.alpha_premultiplied = JXL_FALSE;
    const float distance = quality.jxl_distance();
    const bool compression = distance > 0.f;
    // Preserve source ICC bytes rather than allowing libjxl to replace a
    // representable profile with structured color metadata. Use Modular for
    // original-profile lossy frames; non-XYB VarDCT has known artifact issues.
    // Encodes without a source ICC retain perceptual XYB for lossy presets.
    const bool keep_icc = source && source->icc_size > 0;
    const bool gain_xyb = codestream && gain_jxl_mode == jxrc::GainMapJxlMode::xyb_vardct && compression;
    const bool gain_non_xyb = codestream && gain_jxl_mode == jxrc::GainMapJxlMode::non_xyb_vardct && compression;
    const bool gain_modular = codestream && gain_jxl_mode == jxrc::GainMapJxlMode::modular && compression;
    info.uses_original_profile = (!compression || keep_icc || gain_non_xyb || gain_modular) ? JXL_TRUE : JXL_FALSE;
    info.intensity_target = intensity;
    JxlColorEncoding color{};
    color.color_space = gray ? JXL_COLOR_SPACE_GRAY : JXL_COLOR_SPACE_RGB;
    color.white_point = JXL_WHITE_POINT_D65;
    color.primaries = cg == UHDR_CG_BT_2100 ? JXL_PRIMARIES_2100 : cg == UHDR_CG_DISPLAY_P3 ? JXL_PRIMARIES_P3 : JXL_PRIMARIES_SRGB;
    color.transfer_function = transfer;
    if(transfer==JXL_TRANSFER_FUNCTION_SRGB && quality.image_gamma!=jxrc::SdrVideoGamma::srgb) {
        if(quality.image_gamma==jxrc::SdrVideoGamma::rec709)color.transfer_function=JXL_TRANSFER_FUNCTION_709;
        else {
            color.transfer_function=JXL_TRANSFER_FUNCTION_GAMMA;
            color.gamma=quality.image_gamma==jxrc::SdrVideoGamma::gamma22?1./2.2:1./2.4;
        }
    }
    if (source) {
        if (source->primaries == 12 || source->primaries == 11) {
            color.primaries = JXL_PRIMARIES_P3;
            color.white_point = source->primaries == 11 ? JXL_WHITE_POINT_DCI : JXL_WHITE_POINT_D65;
        } else if (source->primaries == 1 || source->primaries == 9) {
            color.primaries = static_cast<JxlPrimaries>(source->primaries);
        } else if (source->primaries == 0 || source->primaries == 2) {
            // Unspecified CICP is rendered as sRGB; JXL has no "unknown" encoding.
            color.primaries = JXL_PRIMARIES_SRGB;
        } else if (!source->icc_size) {
            float xy[8];avifColorPrimariesGetValues(static_cast<avifColorPrimaries>(source->primaries), xy);
            color.primaries = JXL_PRIMARIES_CUSTOM;color.white_point = JXL_WHITE_POINT_CUSTOM;
            color.primaries_red_xy[0]=xy[0];color.primaries_red_xy[1]=xy[1];
            color.primaries_green_xy[0]=xy[2];color.primaries_green_xy[1]=xy[3];
            color.primaries_blue_xy[0]=xy[4];color.primaries_blue_xy[1]=xy[5];
            color.white_point_xy[0]=xy[6];color.white_point_xy[1]=xy[7];
        }
        color.transfer_function = static_cast<JxlTransferFunction>(source->transfer);
        if (source->transfer == 4 || source->transfer == 5) {
            color.transfer_function = JXL_TRANSFER_FUNCTION_GAMMA;
            color.gamma = source->transfer == 4 ? 1.0/2.2 : 1.0/2.8;
        } else if (source->transfer == 6 || source->transfer == 14 || source->transfer == 15) {
            color.transfer_function = JXL_TRANSFER_FUNCTION_709;
        } else if (source->transfer == 0 || source->transfer == 2) {
            color.transfer_function = JXL_TRANSFER_FUNCTION_SRGB;
        }
    }
    color.rendering_intent = JXL_RENDERING_INTENT_RELATIVE;
    if(cmyk && JxlEncoderSetCodestreamLevel(encoder.get(),10)!=JXL_ENC_SUCCESS)return -62;
    if (JxlEncoderSetBasicInfo(encoder.get(), &info) != JXL_ENC_SUCCESS ||
        (source && source->icc_size ?
            JxlEncoderSetICCProfile(encoder.get(), source->icc, source->icc_size) :
            JxlEncoderSetColorEncoding(encoder.get(), &color)) != JXL_ENC_SUCCESS) return -62;
    if(cmyk) {
        JxlExtraChannelInfo black;JxlEncoderInitExtraChannelInfo(JXL_CHANNEL_BLACK,&black);
        black.bits_per_sample=info.bits_per_sample;black.exponent_bits_per_sample=info.exponent_bits_per_sample;
        if(JxlEncoderSetExtraChannelInfo(encoder.get(),0,&black)!=JXL_ENC_SUCCESS)return -62;
    }
    auto* frame = JxlEncoderFrameSettingsCreate(encoder.get(), nullptr);
    const bool lossless_float32 = !compression && info.bits_per_sample == 32 && info.exponent_bits_per_sample == 8;
    // Lossless and ICC-preserving lossy use original-profile / modular coding.
    // High/mid/low without an ICC use perceptual XYB at distances 0.5/1.0/1.5,
    // preserving primaries, transfer and HDR intensity target. Alpha remains
    // lossless in every preset.
    const int effort = quality.jxl_effort(lossless_float32);
    if (!frame || JxlEncoderSetFrameLossless(frame, compression ? JXL_FALSE : JXL_TRUE) != JXL_ENC_SUCCESS ||
        JxlEncoderSetFrameDistance(frame, distance) != JXL_ENC_SUCCESS ||
        (compression && (keep_icc || gain_modular) && JxlEncoderFrameSettingsSetOption(frame, JXL_ENC_FRAME_SETTING_MODULAR, 1) != JXL_ENC_SUCCESS) ||
        (gain_xyb && (JxlEncoderFrameSettingsSetOption(frame, JXL_ENC_FRAME_SETTING_MODULAR, 0) != JXL_ENC_SUCCESS ||
                      JxlEncoderFrameSettingsSetOption(frame, JXL_ENC_FRAME_SETTING_COLOR_TRANSFORM, 0) != JXL_ENC_SUCCESS)) ||
        (gain_non_xyb && (JxlEncoderFrameSettingsSetOption(frame, JXL_ENC_FRAME_SETTING_MODULAR, 0) != JXL_ENC_SUCCESS ||
                          JxlEncoderFrameSettingsSetOption(frame, JXL_ENC_FRAME_SETTING_COLOR_TRANSFORM, gray ? 1 : 2) != JXL_ENC_SUCCESS)) ||
        (alpha && JxlEncoderSetExtraChannelDistance(frame, 0, 0.f) != JXL_ENC_SUCCESS) ||
        JxlEncoderFrameSettingsSetOption(frame, JXL_ENC_FRAME_SETTING_EFFORT, effort) != JXL_ENC_SUCCESS ||
        JxlEncoderFrameSettingsSetOption(frame, JXL_ENC_FRAME_SETTING_DECODING_SPEED, compression ? 0 : 2) != JXL_ENC_SUCCESS) return -63;
    if (quality.progressive && !codestream) {
        if (!compression || keep_icc || gain_modular) {
            if (JxlEncoderFrameSettingsSetOption(frame, JXL_ENC_FRAME_SETTING_RESPONSIVE, 1) != JXL_ENC_SUCCESS) return -63;
        } else {
            if ((quality.jxl_progressive_ac &&
                 JxlEncoderFrameSettingsSetOption(frame, JXL_ENC_FRAME_SETTING_QPROGRESSIVE_AC, 1) != JXL_ENC_SUCCESS) ||
                (quality.jxl_progressive_dc &&
                 JxlEncoderFrameSettingsSetOption(frame, JXL_ENC_FRAME_SETTING_PROGRESSIVE_DC, 1) != JXL_ENC_SUCCESS)) return -63;
            if ((alpha || cmyk) && quality.jxl_progressive_ac &&
                JxlEncoderFrameSettingsSetOption(frame, JXL_ENC_FRAME_SETTING_RESPONSIVE, 0) != JXL_ENC_SUCCESS) return -63;
        }
    }
    // libjxl 0.12's weighted predictor can overflow its signed residual when
    // lossless float32 bit patterns cross zero. A zero predictor with no MA
    // learning stores those patterns exactly without reducing pixel precision.
    if (lossless_float32) {
        if (JxlEncoderFrameSettingsSetOption(frame, JXL_ENC_FRAME_SETTING_MODULAR_PREDICTOR, 0) != JXL_ENC_SUCCESS ||
            JxlEncoderFrameSettingsSetFloatOption(frame, JXL_ENC_FRAME_SETTING_MODULAR_MA_TREE_LEARNING_PERCENT, 0.f) != JXL_ENC_SUCCESS) return -63;
    }
    const unsigned output_channels = (gray ? 1u : 3u) + (alpha ? 1u : 0u);
    const JxlPixelFormat format{output_channels, type, JXL_NATIVE_ENDIAN, 0};
    const size_t sample_bytes = type == JXL_TYPE_UINT8 ? 1 : type == JXL_TYPE_FLOAT ? 4 : 2;
    if (quality.exif_size || gain_map_box) {
        if (JxlEncoderUseContainer(encoder.get(), JXL_TRUE) != JXL_ENC_SUCCESS ||
            JxlEncoderUseBoxes(encoder.get()) != JXL_ENC_SUCCESS) return -62;
        if (quality.exif_size) {
            std::vector<uint8_t> box(4 + quality.exif_size, 0);
            std::copy(quality.exif, quality.exif + quality.exif_size, box.begin() + 4);
            if (JxlEncoderAddBox(encoder.get(), "Exif", box.data(), box.size(), JXL_FALSE) != JXL_ENC_SUCCESS) return -62;
        }
        if (gain_map_box) {
            if (JxlEncoderAddBox(encoder.get(), "jhgm", gain_map_box->data(), gain_map_box->size(), JXL_FALSE) != JXL_ENC_SUCCESS) return -62;
            std::vector<uint8_t>().swap(*gain_map_box);
        }
        JxlEncoderCloseBoxes(encoder.get());
    }
    std::vector<uint8_t> gray_alpha;
    const void* input = rgba;
    if (input_channels != output_channels) {
        gray_alpha.resize(pixels * sample_bytes * output_channels);
        for (size_t i=0;i<pixels;++i) {
            std::memcpy(gray_alpha.data()+i*sample_bytes*output_channels, static_cast<const uint8_t*>(rgba)+i*sample_bytes*input_channels, sample_bytes*(gray?1:3));
            if (alpha) std::memcpy(gray_alpha.data()+(i*output_channels+(gray?1:3))*sample_bytes,
                static_cast<const uint8_t*>(rgba)+(i*input_channels+input_channels-1)*sample_bytes, sample_bytes);
        }
        input = gray_alpha.data();
    }
    const bool use_chunked = !cmyk && !alpha && !codestream && (w > 2048 || h > 2048) &&
        !lossless_float32 && (!compression || (!keep_icc && !gain_modular));
    if (use_chunked) {
        if (JxlEncoderFrameSettingsSetOption(frame, JXL_ENC_FRAME_SETTING_BUFFERING, 2) != JXL_ENC_SUCCESS) return -63;
        struct ChunkSource {
            const uint8_t* data;
            size_t row_bytes;
            size_t pixel_bytes;
            JxlPixelFormat format;
        } chunk_src{
            static_cast<const uint8_t*>(input),
            size_t(w) * sample_bytes * output_channels,
            sample_bytes * output_channels,
            format,
        };
        JxlChunkedFrameInputSource source_cb{};
        source_cb.opaque = &chunk_src;
        source_cb.get_color_channels_pixel_format = [](void* opaque, JxlPixelFormat* pf) {
            *pf = static_cast<ChunkSource*>(opaque)->format;
        };
        source_cb.get_color_channel_data_at = [](void* opaque, size_t xpos, size_t ypos, size_t, size_t, size_t* row_offset) -> const void* {
            const auto* s = static_cast<const ChunkSource*>(opaque);
            *row_offset = s->row_bytes;
            return s->data + ypos * s->row_bytes + xpos * s->pixel_bytes;
        };
        source_cb.release_buffer = [](void*, const void*) {};
        if (JxlEncoderAddChunkedFrame(frame, JXL_TRUE, source_cb) != JXL_ENC_SUCCESS) return -64;
        const int rc = write_jxl_output(encoder.get(), path, codestream);
        std::vector<uint8_t>().swap(gray_alpha);
        if (frame_pixels.release) frame_pixels.release();
        return rc;
    }
    if (JxlEncoderAddImageFrame(frame, &format, input, pixels * sample_bytes * output_channels) != JXL_ENC_SUCCESS) return -64;
    if(cmyk) {
        std::vector<uint8_t> black(pixels*sample_bytes);
        for(size_t i=0;i<pixels;++i)std::memcpy(black.data()+i*sample_bytes,static_cast<const uint8_t*>(rgba)+(i*4+3)*sample_bytes,sample_bytes);
        const JxlPixelFormat black_format{1,type,JXL_NATIVE_ENDIAN,0};
        if(JxlEncoderSetExtraChannelBuffer(frame,&black_format,black.data(),black.size(),0)!=JXL_ENC_SUCCESS)return -64;
    }
    std::vector<uint8_t>().swap(gray_alpha);
    if(frame_pixels.release)frame_pixels.release();
    JxlEncoderCloseInput(encoder.get());
    return write_jxl_output(encoder.get(), path, codestream);
}

// SDR output is transfer-encoded integer RGB, independent of working precision.
template<class Sample>
static int encode_jxl_sdr(unsigned w,unsigned h,const Sample* rgba,uhdr_color_gamut_t cg,
                              const char* path,StillEncodeQuality quality) {
    const size_t pixels=size_t(w)*h;
    const bool sixteen=quality.source_bits>8;
    const bool opaque=quality.remove_alpha||all_alpha_opaque(rgba,pixels);
    const unsigned out_ch=opaque?3u:4u;
    const size_t samples=pixels*out_ch;
    auto pack=[&](auto& output,unsigned maximum) {
        for(size_t i=0;i<pixels;++i) {
            for(unsigned c=0;c<3;++c) {
                float value;
                if constexpr(std::is_same_v<Sample,uint16_t>)value=half_to_float(rgba[i*4+c]);
                else value=rgba[i*4+c];
                if(!std::isfinite(value))value=0.f;
                output[i*out_ch+c]=static_cast<typename std::decay_t<decltype(output)>::value_type>(
                    std::lround(still_gamma::encode(value,quality.image_gamma)*maximum));
            }
            if(!opaque) {
                float a;
                if constexpr(std::is_same_v<Sample,uint16_t>)a=half_to_float(rgba[i*4+3]);
                else a=rgba[i*4+3];
                if(!std::isfinite(a))a=0.f;
                output[i*out_ch+3]=static_cast<typename std::decay_t<decltype(output)>::value_type>(
                    std::lround(std::clamp(a,0.f,1.f)*maximum));
            }
        }
        if (quality.release_input) quality.release_input();
    };
    if(sixteen) {
        std::vector<uint16_t> encoded(samples);pack(encoded,65535);
        return encode_jxl_pixels(w,h,JxlPixels(encoded),cg,path,quality,JXL_TYPE_UINT16,JXL_TRANSFER_FUNCTION_SRGB,kSdrWhiteNits,
            nullptr,nullptr,nullptr,jxrc::GainMapJxlMode::automatic,opaque);
    }
    std::vector<uint8_t> encoded(samples);pack(encoded,255);
    return encode_jxl_pixels(w,h,JxlPixels(encoded),cg,path,quality,JXL_TYPE_UINT8,JXL_TRANSFER_FUNCTION_SRGB,kSdrWhiteNits,
        nullptr,nullptr,nullptr,jxrc::GainMapJxlMode::automatic,opaque);
}

// The caller owns straight-alpha linear half samples. Normalize HDR to its
// declared luminance for linear JXL. PQ codes retain the absolute 10000-nit
// reference, while intensity_target reports the measured content peak (MaxCLL).
int encode_jxl_f16(unsigned w, unsigned h, uint16_t* rgba, uhdr_color_gamut_t cg,
                   bool hdr, const char* path, StillEncodeQuality quality, bool pq) {
    const size_t pixels = static_cast<size_t>(w) * h;
    if (!rgba || !path || !pixels) return -60;
    if(!hdr&&!pq)return encode_jxl_sdr(w,h,rgba,cg,path,quality);
    float peak = pq ? kMaxLinear : 1.f;
    float pq_intensity = 1.f;
    if (hdr || pq) {
        std::array<float, 8> peaks{};
        const unsigned jobs = hdr_pixel_jobs(pixels);
        hdr_parallel_pixels(pixels, jobs, [&](size_t begin, size_t end, unsigned job) {
            float p = pq ? 0.f : 1.f;
            for (size_t i = begin; i < end; ++i) {
                for (unsigned c = 0; c < 3; ++c) {
                    const float v = half_to_float(rgba[4 * i + c]);
                    if (std::isfinite(v)) p = std::max(p, v);
                }
            }
            peaks[job] = p;
        });
        const float found = *std::max_element(peaks.begin(), peaks.end());
        if (pq) pq_intensity = std::clamp(found * kSdrWhiteNits, 1.f, kMaxNits);
        else peak = std::clamp(found, 400.f / kSdrWhiteNits, kMaxLinear);
    }
    const float intensity = pq ? pq_intensity : hdr ? peak * kSdrWhiteNits : kSdrWhiteNits;
    // One table also bounds invalid input and avoids per-channel floating-point
    // conversion in the image loop. Alpha stays straight; PQ converts its
    // storage to the same uint16 precision as the color channels.
    std::vector<uint16_t> table(65536);
    for (size_t code = 0; code < table.size(); ++code) {
        float v = half_to_float(static_cast<uint16_t>(code));
        if (!std::isfinite(v) || v < 0.f) v = 0.f;
        table[code] = pq ? static_cast<uint16_t>(std::lround(linear_to_pq_code(v) * 65535.f)) :
                           float_to_half(std::min(v, peak) / peak);
    }
    hdr_parallel_pixels(pixels, hdr_pixel_jobs(pixels), [&](size_t begin, size_t end, unsigned) {
        for (size_t i = begin; i < end; ++i) {
            for (unsigned c = 0; c < 3; ++c) rgba[4 * i + c] = table[rgba[4 * i + c]];
            if (pq) {
                float alpha = half_to_float(rgba[4 * i + 3]);
                if (!std::isfinite(alpha)) alpha = 0.f;
                rgba[4 * i + 3] = static_cast<uint16_t>(std::lround(std::clamp(alpha, 0.f, 1.f) * 65535.f));
            }
        }
    });
    return encode_jxl_pixels(w, h, rgba, cg, path, quality,
                             pq ? JXL_TYPE_UINT16 : JXL_TYPE_FLOAT16,
                             pq ? JXL_TRANSFER_FUNCTION_PQ : JXL_TRANSFER_FUNCTION_LINEAR, intensity);
}

int encode_jxl_f32(unsigned w,unsigned h,const float* rgba,uhdr_color_gamut_t cg,
                   bool hdr,const char* path,StillEncodeQuality quality,bool pq,bool hlg) {
    const size_t pixels=static_cast<size_t>(w)*h;
    if(!rgba||!path||!w||!h||pixels>SIZE_MAX/16||(pq&&hlg))return -60;
    if(hlg) {
        const bool opaque=quality.remove_alpha||all_alpha_opaque(rgba,pixels);
        const unsigned out_ch=opaque?3u:4u;
        std::vector<uint16_t> encoded(pixels*out_ch);
        hdr_parallel_pixels(pixels,hdr_pixel_jobs(pixels),[&](size_t begin,size_t end,unsigned){
            for(size_t i=begin;i<end;++i) {
                float r=rgba[i*4],g=rgba[i*4+1],b=rgba[i*4+2];
                linear_to_hlg_rgb(r,g,b,cg);
                encoded[i*out_ch]=uint16_t(std::lround(r*65535.f));
                encoded[i*out_ch+1]=uint16_t(std::lround(g*65535.f));
                encoded[i*out_ch+2]=uint16_t(std::lround(b*65535.f));
                if(!opaque) {
                    const float a=std::isfinite(rgba[i*4+3])?std::clamp(rgba[i*4+3],0.f,1.f):0.f;
                    encoded[i*out_ch+3]=uint16_t(std::lround(a*65535.f));
                }
            }
        });
        if (quality.release_input) quality.release_input();
        return encode_jxl_pixels(w,h,JxlPixels(encoded),cg,path,quality,JXL_TYPE_UINT16,JXL_TRANSFER_FUNCTION_HLG,1000.f,
            nullptr,nullptr,nullptr,jxrc::GainMapJxlMode::automatic,opaque);
    }
    if(!hdr&&!pq)return encode_jxl_sdr(w,h,rgba,cg,path,quality);
    auto* analysis=quality.analysis&&quality.analysis->matches(rgba,pixels,cg)?quality.analysis:nullptr;
    const bool collect=pq&&analysis&&!analysis->pq_ready();
    std::array<PqAnalysisAccumulator,8> statistics{};
    float peak=pq?kMaxLinear:1.f;
    float pq_intensity=1.f;
    const unsigned jobs=hdr_pixel_jobs(pixels);
    const bool opaque=quality.remove_alpha||all_alpha_opaque(rgba,pixels);
    const unsigned out_ch=opaque?3u:4u;
    if((hdr||pq)&&!collect) {
        float found=1.f;
        if(analysis)found=analysis->peak();
        else {
            std::array<float,8> peaks{};
            hdr_parallel_pixels(pixels,jobs,[&](size_t begin,size_t end,unsigned job){
                float local=pq?0.f:1.f;
                for(size_t i=begin;i<end;++i)for(unsigned c=0;c<3;++c)
                    if(std::isfinite(rgba[4*i+c]))local=std::max(local,rgba[4*i+c]);
                peaks[job]=local;
            });
            found=*std::max_element(peaks.begin(),peaks.end());
        }
        if(pq)pq_intensity=std::clamp(found*kSdrWhiteNits,1.f,kMaxNits);
        else peak=std::max(found,400.f/kSdrWhiteNits);
    }
    // Quantize directly into the encoder input. Light statistics still use
    // the unquantized PQ code, including when shared with other exports.
    const bool packed=pq || quality.jxl_half;
    std::vector<float> encoded(packed?0:pixels*out_ch);
    std::vector<uint16_t> encoded16(packed?pixels*out_ch:0);
    const auto store=[&](size_t index,float value) {
        if(pq)encoded16[index]=static_cast<uint16_t>(std::lround(std::clamp(value,0.f,1.f)*65535.f));
        else if(packed)encoded16[index]=float_to_half(value);
        else encoded[index]=value;
    };
    hdr_parallel_pixels(pixels,jobs,[&](size_t begin,size_t end,unsigned job){
        for(size_t i=begin;i<end;++i) {
            float raw_peak=0.f,code_peak=0.f;
            for(unsigned c=0;c<3;++c) {
                float v=rgba[4*i+c];if(!std::isfinite(v))v=0.f;
                if(collect)raw_peak=std::max(raw_peak,v);
                if(pq||!hdr)v=std::clamp(v,0.f,peak);
                const float code=pq?linear_to_pq_code(v):v/peak;
                store(out_ch*i+c,code);
                if(collect)code_peak=std::max(code_peak,code);
            }
            if(collect)statistics[job].observe(raw_peak,code_peak);
            if(!opaque) {
                float alpha=rgba[4*i+3];if(!std::isfinite(alpha))alpha=0.f;
                store(out_ch*i+3,std::clamp(alpha,0.f,1.f));
            }
        }
    });
    if(collect) {
        analysis->record_pq(statistics);
        pq_intensity=std::clamp(analysis->peak()*kSdrWhiteNits,1.f,kMaxNits);
    }
    const float intensity=pq?pq_intensity:hdr?peak*kSdrWhiteNits:kSdrWhiteNits;
    if (quality.release_input) quality.release_input();
    if(packed) {
        return encode_jxl_pixels(w,h,JxlPixels(encoded16),cg,path,quality,pq?JXL_TYPE_UINT16:JXL_TYPE_FLOAT16,
            pq?JXL_TRANSFER_FUNCTION_PQ:JXL_TRANSFER_FUNCTION_LINEAR,intensity,
            nullptr,nullptr,nullptr,jxrc::GainMapJxlMode::automatic,opaque);
    }
    return encode_jxl_pixels(w,h,JxlPixels(encoded),cg,path,quality,JXL_TYPE_FLOAT,
        pq?JXL_TRANSFER_FUNCTION_PQ:JXL_TRANSFER_FUNCTION_LINEAR,intensity,
        nullptr,nullptr,nullptr,jxrc::GainMapJxlMode::automatic,opaque);
}

int encode_jxl_u8(unsigned w, unsigned h, const uint8_t* rgba, uhdr_color_gamut_t cg,
                   const char* path, StillEncodeQuality quality) {
    return encode_jxl_pixels(w, h, rgba, cg, path, quality, JXL_TYPE_UINT8,
                             JXL_TRANSFER_FUNCTION_SRGB, kSdrWhiteNits);
}

// JPEG transcoding preserves compressed coefficients and reconstruction metadata.
// No RGB conversion or distance setting is involved.
int encode_jxl_source(unsigned w, unsigned h, const void* rgba, bool sixteen,
                      const StillSourceColor& source, const char* path, StillEncodeQuality quality) {
    auto color = source;
    if (quality.jxl_xyb && quality.jxl_distance() > 0 && color.icc_size &&
        !color.cmyk && !color.gray && color.channels >= 3 && !color.exponent_bits &&
        (color.transfer == 2 || color.transfer == 13)) {
        if (const int primaries = jxl_xyb_primaries(color.icc, color.icc_size)) {
            color.primaries = primaries;
            color.transfer = 13;
            color.icc = nullptr;
            color.icc_size = 0;
        }
    }
    JxlPixels input(rgba);
    input.release = std::move(quality.release_input);
    return encode_jxl_pixels(w, h, std::move(input), UHDR_CG_BT_709, path, quality,
        color.exponent_bits ? (color.bits <= 16 ? JXL_TYPE_FLOAT16 : JXL_TYPE_FLOAT) : sixteen ? JXL_TYPE_UINT16 : JXL_TYPE_UINT8,
        static_cast<JxlTransferFunction>(color.transfer),
        color.intensity_target > 0.f ? color.intensity_target : color.transfer == 16 ? 10000.f : color.transfer == 18 ? 1000.f : kSdrWhiteNits, &color);
}

int transcode_jpeg(const uint8_t* data, size_t size, const char* path, bool keep_exif, int effort, bool progressive,
                   const std::vector<uint8_t>* gain_map_box, bool progressive_dc, bool progressive_ac, bool fallback) {
    auto encoder = JxlEncoderMake(nullptr);
    auto runner = JxlThreadParallelRunnerMake(nullptr, jxrc_limit_threads(std::min(4u,std::max(1u,std::thread::hardware_concurrency()))));
    if (!encoder || !runner || JxlEncoderSetParallelRunner(encoder.get(),JxlThreadParallelRunner,runner.get())!=JXL_ENC_SUCCESS ||
        JxlEncoderStoreJPEGMetadata(encoder.get(),keep_exif?JXL_TRUE:JXL_FALSE)!=JXL_ENC_SUCCESS) return -61;
    if (gain_map_box && !gain_map_box->empty()) {
        if (JxlEncoderUseContainer(encoder.get(), JXL_TRUE) != JXL_ENC_SUCCESS ||
            JxlEncoderUseBoxes(encoder.get()) != JXL_ENC_SUCCESS ||
            JxlEncoderAddBox(encoder.get(), "jhgm", gain_map_box->data(), gain_map_box->size(), JXL_FALSE) != JXL_ENC_SUCCESS) return -62;
    }
    auto* frame=JxlEncoderFrameSettingsCreate(encoder.get(),nullptr);
    if (!frame || JxlEncoderFrameSettingsSetOption(frame,JXL_ENC_FRAME_SETTING_JPEG_KEEP_EXIF,keep_exif?1:0)!=JXL_ENC_SUCCESS ||
        (effort && JxlEncoderFrameSettingsSetOption(frame,JXL_ENC_FRAME_SETTING_EFFORT,effort)!=JXL_ENC_SUCCESS) ||
        (progressive && ((progressive_ac && JxlEncoderFrameSettingsSetOption(frame,JXL_ENC_FRAME_SETTING_QPROGRESSIVE_AC,1)!=JXL_ENC_SUCCESS) ||
                         (progressive_dc && JxlEncoderFrameSettingsSetOption(frame,JXL_ENC_FRAME_SETTING_PROGRESSIVE_DC,1)!=JXL_ENC_SUCCESS)))) return -68;
    if (JxlEncoderAddJPEGFrame(frame,data,size)!=JXL_ENC_SUCCESS) {
        const auto err = static_cast<int>(JxlEncoderGetError(encoder.get()));
        if (!fallback) {
            std::fprintf(stderr, "JPEG transcoding failed in libjxl (error %d): input JPEG may be corrupt, non-standard, or unsupported\n", err);
            return -68;
        }
        std::fprintf(stderr, "JPEG transcoding failed in libjxl (error %d); retrying via lossless DCT coefficient normalization\n", err);
        std::vector<uint8_t> normalized;
        if (!normalize_jpeg_coefficients(data, size, normalized)) {
            std::fprintf(stderr, "JPEG DCT coefficient normalization failed\n");
            return -68;
        }
        return transcode_jpeg(normalized.data(), normalized.size(), path, keep_exif, effort, progressive,
                              gain_map_box, progressive_dc, progressive_ac, false);
    }
    // CloseBoxes must follow AddJPEGFrame because libjxl queues Exif/xml/jbrd boxes inside it.
    JxlEncoderCloseInput(encoder.get());
    return write_jxl_output(encoder.get(),path);
}

int build_jxl_gain_map_box_lossless(const avifGainMap* gm, const uint8_t* pixels,
                                    unsigned map_w, unsigned map_h, unsigned channels,
                                    bool gray, int base_primaries, int effort,
                                    std::vector<uint8_t>& out_box) {
    out_box.clear();
    if (!gm || !pixels || !map_w || !map_h || (channels != 1 && channels != 3)) return -60;
    ultrahdr::uhdr_gainmap_metadata_frac metadata{};
    metadata.useBaseColorSpace = gm->useBaseColorSpace ? true : false;
    metadata.baseHdrHeadroomN = gm->baseHdrHeadroom.n;
    metadata.baseHdrHeadroomD = gm->baseHdrHeadroom.d;
    metadata.alternateHdrHeadroomN = gm->alternateHdrHeadroom.n;
    metadata.alternateHdrHeadroomD = gm->alternateHdrHeadroom.d;
    for (unsigned c = 0; c < 3; ++c) {
        metadata.gainMapMinN[c] = gm->gainMapMin[c].n;
        metadata.gainMapMinD[c] = gm->gainMapMin[c].d;
        metadata.gainMapMaxN[c] = gm->gainMapMax[c].n;
        metadata.gainMapMaxD[c] = gm->gainMapMax[c].d;
        metadata.gainMapGammaN[c] = gm->gainMapGamma[c].n;
        metadata.gainMapGammaD[c] = gm->gainMapGamma[c].d;
        metadata.baseOffsetN[c] = gm->baseOffset[c].n;
        metadata.baseOffsetD[c] = gm->baseOffset[c].d;
        metadata.alternateOffsetN[c] = gm->alternateOffset[c].n;
        metadata.alternateOffsetD[c] = gm->alternateOffset[c].d;
    }
    std::vector<uint8_t> metadata_bytes;
    if (metadata.encodeGainmapMetadata(&metadata, metadata_bytes).error_code != UHDR_CODEC_OK) return -68;

    JxlGainMapBundle bundle{};
    bundle.gain_map_metadata_size = static_cast<uint16_t>(metadata_bytes.size());
    bundle.gain_map_metadata = metadata_bytes.data();
    // libjxl 0.12.0 calls memcpy even for zero-length fields.
    bundle.alt_icc = gm->altICC.size ? gm->altICC.data : metadata_bytes.data();
    bundle.alt_icc_size = gm->altICC.size;
    bundle.gain_map = metadata_bytes.data();
    if (gm->altICC.size == 0) {
        bundle.has_color_encoding = JXL_TRUE;
        bundle.color_encoding.color_space = JXL_COLOR_SPACE_RGB;
        bundle.color_encoding.white_point = JXL_WHITE_POINT_D65;
        const int alt_p = (gm->altColorPrimaries == 0 || gm->altColorPrimaries == 2)
            ? base_primaries : int(gm->altColorPrimaries);
        if (alt_p == 11) bundle.color_encoding.white_point = JXL_WHITE_POINT_DCI;
        bundle.color_encoding.primaries = alt_p == 9 ? JXL_PRIMARIES_2100 :
            (alt_p == 11 || alt_p == 12) ? JXL_PRIMARIES_P3 : JXL_PRIMARIES_SRGB;
        bundle.color_encoding.transfer_function = JXL_TRANSFER_FUNCTION_PQ;
        bundle.color_encoding.rendering_intent = JXL_RENDERING_INTENT_RELATIVE;
    } else {
        bundle.has_color_encoding = JXL_FALSE;
    }
    size_t header_size = 0;
    if (!JxlGainMapGetBundleSize(&bundle, &header_size)) return -68;
    out_box.resize(header_size);
    if (!JxlGainMapWriteBundle(&bundle, out_box.data(), out_box.size(), nullptr)) {
        out_box.clear();
        return -68;
    }

    StillEncodeQuality gain_quality(0);
    gain_quality.custom_distance = 0.f;
    if (effort > 0) {
        gain_quality.preset = 4;
        gain_quality.custom_distance = 0.f;
        gain_quality.custom_jxl_effort = effort;
    }
    StillSourceColor gain_color;
    gain_color.channels = channels;
    gain_color.gray = gray;
    gain_color.bits = 8;
    gain_color.transfer = JXL_TRANSFER_FUNCTION_LINEAR;
    const int rc = encode_jxl_pixels(map_w, map_h, pixels, UHDR_CG_BT_709, nullptr, gain_quality,
        JXL_TYPE_UINT8, JXL_TRANSFER_FUNCTION_LINEAR, kSdrWhiteNits, &gain_color, nullptr, &out_box,
        jxrc::GainMapJxlMode::modular);
    if (rc != 0) {
        out_box.clear();
        return rc;
    }
    const size_t stream_size = out_box.size() - header_size;
    if (stream_size < 2 || stream_size > UINT32_MAX ||
        out_box[header_size] != 0xff || out_box[header_size + 1] != 0x0a) {
        out_box.clear();
        return -68;
    }
    return 0;
}

namespace {
constexpr float kJxlGainOffset = 1.f / 64.f;

struct GainMapRange {
    std::array<float, 3> min{};
    std::array<float, 3> max{};
    float peak = 1.f;
    bool opaque = true;
};

static float bounded_linear(float value, float maximum) {
    return std::isfinite(value) ? std::clamp(value, 0.f, maximum) : 0.f;
}

template<class Sample>
const std::vector<float>& sdr_lin_lut() {
    static const std::vector<float> table = [] {
        constexpr unsigned count = unsigned(std::numeric_limits<Sample>::max()) + 1u;
        constexpr float inv_max = 1.f / float(std::numeric_limits<Sample>::max());
        std::vector<float> lut(count);
        for (unsigned i = 0; i < count; ++i) lut[i] = srgb_eotf(float(i) * inv_max);
        return lut;
    }();
    return table;
}

template<class Sample>
const std::vector<float>& sdr_log2_lut() {
    static const std::vector<float> table = [] {
        const auto& lin = sdr_lin_lut<Sample>();
        std::vector<float> lut(lin.size());
        for (size_t i = 0; i < lin.size(); ++i) lut[i] = std::log2(lin[i] + kJxlGainOffset);
        return lut;
    }();
    return table;
}

template<class Sample>
inline Sample round_nonneg(float v) {
    return static_cast<Sample>(v + 0.5f);
}

inline void map_oriented_coord(unsigned x, unsigned y, unsigned w, unsigned h,
                               unsigned orientation, unsigned& dx, unsigned& dy) {
    switch (orientation) {
    case 2: dx = w - 1 - x; dy = y; break;
    case 3: dx = w - 1 - x; dy = h - 1 - y; break;
    case 4: dx = x; dy = h - 1 - y; break;
    case 5: dx = y; dy = x; break;
    case 6: dx = h - 1 - y; dy = x; break;
    case 7: dx = h - 1 - y; dy = w - 1 - x; break;
    case 8: dx = y; dy = w - 1 - x; break;
    default: dx = x; dy = y; break;
    }
}

template<class Sample>
int encode_jxl_with_gain_map(unsigned w, unsigned h, const float* rgba, uhdr_color_gamut_t gamut,
                            const char* path, StillEncodeQuality quality, const float* sdr_base,
                            const uint16_t* sdr_base_f16, std::vector<uint16_t>* mutable_sdr_base_f16) {
    constexpr float sample_max = std::numeric_limits<Sample>::max();
    constexpr auto base_type = sizeof(Sample) == 1 ? JXL_TYPE_UINT8 : JXL_TYPE_UINT16;
    const size_t pixels = size_t(w) * h;
    const unsigned jobs = hdr_pixel_jobs(pixels);
    const bool rgb_map = quality.gain_map_rgb();
    const unsigned map_channels = rgb_map ? 3u : 1u;
    const float yr = gamut == UHDR_CG_DISPLAY_P3 ? 0.2289746f : gamut == UHDR_CG_BT_2100 ? 0.2627f : 0.2126f;
    const float yb = gamut == UHDR_CG_DISPLAY_P3 ? 0.0792869f : gamut == UHDR_CG_BT_2100 ? 0.0593f : 0.0722f;
    const float yg = 1.f - yr - yb;
    const auto& lin_lut = sdr_lin_lut<Sample>();
    const auto& log2_lut = sdr_log2_lut<Sample>();
    std::vector<Sample> base;
    bool inplace_base = false;
    if constexpr (std::is_same_v<Sample, uint16_t>) {
        if (mutable_sdr_base_f16 && mutable_sdr_base_f16->size() == pixels * 4) {
            base.swap(*mutable_sdr_base_f16);
            inplace_base = true;
        }
    }
    if (!inplace_base) base.resize(pixels * 4);
    std::array<GainMapRange, 8> ranges{};
    // Compute gain against the actual quantized SDR base in the same primaries.
    const auto log_gain_rgb = [&](size_t i, unsigned c) {
        const float alt = bounded_linear(rgba[i*4+c], kMaxLinear);
        return std::log2(alt + kJxlGainOffset) - log2_lut[base[i*4+c]];
    };
    const auto log_gain_mono = [&](size_t i) {
        const float alt = yr * bounded_linear(rgba[i*4], kMaxLinear) +
                          yg * bounded_linear(rgba[i*4+1], kMaxLinear) +
                          yb * bounded_linear(rgba[i*4+2], kMaxLinear);
        const float sdr = yr * lin_lut[base[i*4]] +
                          yg * lin_lut[base[i*4+1]] +
                          yb * lin_lut[base[i*4+2]];
        return std::log2((alt + kJxlGainOffset) / (sdr + kJxlGainOffset));
    };
    hdr_parallel_pixels(pixels, jobs, [&](size_t begin, size_t end, unsigned job) {
        auto& range = ranges[job];
        for (size_t i = begin; i < end; ++i) {
            const float alpha = bounded_linear(rgba[i*4+3], 1.f);
            const Sample packed_alpha = round_nonneg<Sample>(alpha * sample_max);
            if (packed_alpha != sample_max) range.opaque = false;
            float sdr_rgb[3];
            for (unsigned c = 0; c < 3; ++c) {
                if (inplace_base) sdr_rgb[c] = half_to_float(base[i*4+c]);
                else if (sdr_base_f16) sdr_rgb[c] = half_to_float(sdr_base_f16[i*4+c]);
                else sdr_rgb[c] = (sdr_base ? sdr_base : rgba)[i*4+c];
            }
            base[i*4+3] = packed_alpha;
            for (unsigned c = 0; c < 3; ++c) {
                base[i*4+c] = round_nonneg<Sample>(srgb_oetf(sdr_rgb[c]) * sample_max);
                if (!base[i*4+3]) continue;
                range.peak = std::max(range.peak, bounded_linear(rgba[i*4+c], kMaxLinear));
                if (rgb_map) {
                    const float gain = log_gain_rgb(i, c);
                    range.min[c] = std::min(range.min[c], gain);
                    range.max[c] = std::max(range.max[c], gain);
                }
            }
            if (!rgb_map && base[i*4+3]) {
                const float gain = log_gain_mono(i);
                range.min[0] = std::min(range.min[0], gain);
                range.max[0] = std::max(range.max[0], gain);
            }
        }
    });
    // SDR base is completely quantized into `base`; release it before allocating gain8/gain16.
    if (quality.release_sdr_base) quality.release_sdr_base();
    auto range = ranges[0];
    for (unsigned job = 1; job < jobs; ++job) {
        for (unsigned c = 0; c < map_channels; ++c) {
            range.min[c] = std::min(range.min[c], ranges[job].min[c]);
            range.max[c] = std::max(range.max[c], ranges[job].max[c]);
        }
        range.peak = std::max(range.peak, ranges[job].peak);
        range.opaque = range.opaque && ranges[job].opaque;
    }
    if (!rgb_map) {
        range.min[1] = range.min[2] = range.min[0];
        range.max[1] = range.max[2] = range.max[0];
    }
    // Round the endpoints outwards to the same fractions stored in metadata.
    constexpr uint32_t denominator = 65536;
    ultrahdr::uhdr_gainmap_metadata_frac metadata{};
    metadata.useBaseColorSpace = true;
    metadata.baseHdrHeadroomD = 1;
    metadata.alternateHdrHeadroomN = static_cast<uint32_t>(std::lround(std::log2(range.peak) * denominator));
    metadata.alternateHdrHeadroomD = denominator;
    for (unsigned c = 0; c < 3; ++c) {
        metadata.gainMapMinN[c] = static_cast<int32_t>(std::floor(range.min[c] * denominator));
        metadata.gainMapMaxN[c] = static_cast<int32_t>(std::ceil(range.max[c] * denominator));
        metadata.gainMapMinD[c] = metadata.gainMapMaxD[c] = denominator;
        metadata.gainMapGammaN[c] = metadata.gainMapGammaD[c] = 1;
        metadata.baseOffsetN[c] = metadata.alternateOffsetN[c] = 1;
        metadata.baseOffsetD[c] = metadata.alternateOffsetD[c] = 64;
        range.min[c] = float(metadata.gainMapMinN[c]) / denominator;
        range.max[c] = float(metadata.gainMapMaxN[c]) / denominator;
    }
    std::vector<uint8_t> metadata_bytes;
    if (metadata.encodeGainmapMetadata(&metadata, metadata_bytes).error_code != UHDR_CODEC_OK) return -68;

    // The nested codestream must also meet level 5's dimension and area bounds.
    unsigned scale = quality.jxl_gain_map_scale();
    unsigned map_w = 1 + (w - 1) / scale;
    unsigned map_h = 1 + (h - 1) / scale;
    while (map_w > (1u << 18) || map_h > (1u << 18) || uint64_t(map_w) * map_h > (1u << 28)) {
        scale *= 2;
        map_w = 1 + (w - 1) / scale;
        map_h = 1 + (h - 1) / scale;
    }
    const size_t map_pixels = size_t(map_w) * map_h;
    const unsigned storage_depth = quality.jxl_gain_map_depth();
    const bool eight_bit = storage_depth == 8;
    std::vector<uint8_t> gain8(eight_bit ? map_pixels * map_channels : 0);
    std::vector<uint16_t> gain16(eight_bit ? 0 : map_pixels * map_channels);
    hdr_parallel_pixels(map_pixels, hdr_pixel_jobs(map_pixels), [&](size_t begin, size_t end, unsigned) {
        for (size_t i = begin; i < end; ++i) {
            const unsigned x = unsigned(i % map_w) * scale;
            const unsigned y = unsigned(i / map_w) * scale;
            std::array<float, 3> sum{};
            unsigned count = 0;
            for (unsigned row = y; row - y < std::min(scale, h - y); ++row) {
                for (unsigned col = x; col - x < std::min(scale, w - x); ++col) {
                    const size_t pixel = size_t(row) * w + col;
                    if (!base[pixel*4+3]) continue;
                    if (rgb_map) {
                        for (unsigned c = 0; c < 3; ++c) sum[c] += log_gain_rgb(pixel, c);
                    } else {
                        sum[0] += log_gain_mono(pixel);
                    }
                    ++count;
                }
            }
            for (unsigned c = 0; c < map_channels; ++c) {
                const float avg = count ? sum[c] / count : 0.f;
                const float span = range.max[c] - range.min[c];
                const float code = span > 0.f ? std::clamp((avg - range.min[c]) / span, 0.f, 1.f) : 0.f;
                if (eight_bit) gain8[i * map_channels + c] = static_cast<uint8_t>(std::lround(code * 255.f));
                else gain16[i * map_channels + c] = static_cast<uint16_t>(std::lround(code * 65535.f));
            }
        }
    });
    // Both quantized planes are complete and all pixel workers have joined.
    // Neither libjxl encode needs the F32 source, SDR base or their analysis.
    quality.analysis=nullptr;
    if (quality.release_input) quality.release_input();
    const float gm_distance = quality.gain_map.distance >= 0.f ? quality.gain_map.distance
        : (quality.gain_map.quality > 0 ? JxlEncoderDistanceFromQuality(float(quality.gain_map.quality))
                                        : quality.jxl_gain_map_preset_distance());
    const jxrc::GainMapJxlMode effective_mode = gm_distance == 0.f ? jxrc::GainMapJxlMode::modular
        : (quality.gain_map.jxl_mode == jxrc::GainMapJxlMode::automatic ? jxrc::GainMapJxlMode::xyb_vardct
                                                                         : quality.gain_map.jxl_mode);
    StillEncodeQuality gain_quality(gm_distance > 0.f ? 4 : 0);
    gain_quality.custom_distance = gm_distance;
    StillSourceColor gain_color;
    gain_color.channels = map_channels;
    gain_color.gray = !rgb_map;
    // Lossless Modular above 12 bits requires a level-10 container, whereas
    // jhgm carries a bare JPEG XL codestream. libjxl scales the 16-bit input.
    gain_color.bits = storage_depth;
    gain_color.transfer = (gm_distance > 0.f && effective_mode == jxrc::GainMapJxlMode::xyb_vardct)
        ? JXL_TRANSFER_FUNCTION_SRGB : JXL_TRANSFER_FUNCTION_LINEAR;
    // The bare codestream occupies the remainder of jhgm, with no length
    // prefix. Serialize just the header and append the encoder output to it.
    JxlGainMapBundle bundle{};
    bundle.gain_map_metadata_size = static_cast<uint16_t>(metadata_bytes.size());
    bundle.gain_map_metadata = metadata_bytes.data();
    // libjxl 0.12.0 calls memcpy even for zero-length fields.
    bundle.alt_icc = metadata_bytes.data();
    bundle.gain_map = metadata_bytes.data();
    bundle.has_color_encoding = JXL_TRUE;
    bundle.color_encoding.color_space = JXL_COLOR_SPACE_RGB;
    bundle.color_encoding.white_point = JXL_WHITE_POINT_D65;
    bundle.color_encoding.primaries = gamut == UHDR_CG_BT_2100 ? JXL_PRIMARIES_2100 :
        gamut == UHDR_CG_DISPLAY_P3 ? JXL_PRIMARIES_P3 : JXL_PRIMARIES_SRGB;
    bundle.color_encoding.transfer_function = JXL_TRANSFER_FUNCTION_PQ;
    bundle.color_encoding.rendering_intent = JXL_RENDERING_INTENT_RELATIVE;
    size_t header_size = 0;
    if (!JxlGainMapGetBundleSize(&bundle, &header_size)) return -68;
    std::vector<uint8_t> box(header_size);
    if (!JxlGainMapWriteBundle(&bundle, box.data(), box.size(), nullptr)) return -68;
    const int rc = encode_jxl_pixels(map_w, map_h, eight_bit ? JxlPixels(gain8) : JxlPixels(gain16), UHDR_CG_BT_709, nullptr, gain_quality,
        eight_bit ? JXL_TYPE_UINT8 : JXL_TYPE_UINT16, static_cast<JxlTransferFunction>(gain_color.transfer),
        kSdrWhiteNits, &gain_color, nullptr, &box, effective_mode);
    if (rc != 0) return rc;
    const size_t stream_size = box.size() - header_size;
    if (stream_size < 2 || stream_size > UINT32_MAX ||
        box[header_size] != 0xff || box[header_size+1] != 0x0a) return -68;

    StillSourceColor base_color;
    const StillSourceColor* base_color_ptr = nullptr;
    if (range.opaque && !quality.remove_alpha) {
        for (size_t i = 0; i < pixels; ++i) {
            base[i*3+0] = base[i*4+0];
            base[i*3+1] = base[i*4+1];
            base[i*3+2] = base[i*4+2];
        }
        base.resize(pixels * 3);
        base.shrink_to_fit();
        base_color.channels = 3;
        base_color.bits = sizeof(Sample) * 8;
        base_color.primaries = gamut == UHDR_CG_BT_2100 ? 9 : gamut == UHDR_CG_DISPLAY_P3 ? 12 : 1;
        base_color.transfer = JXL_TRANSFER_FUNCTION_SRGB;
        base_color.intensity_target = kSdrWhiteNits;
        base_color_ptr = &base_color;
    }
    return encode_jxl_pixels(w, h, JxlPixels(base), gamut, path, quality, base_type,
        JXL_TRANSFER_FUNCTION_SRGB, kSdrWhiteNits, base_color_ptr, &box);
}
template<class Sample>
int encode_jxl_with_gain_map_streaming(
    unsigned w, unsigned h, uhdr_color_gamut_t gamut, const char* path,
    StillEncodeQuality quality,
    const std::function<bool(unsigned y0, unsigned rows, std::vector<float>& hdr_strip, std::vector<float>* sdr_strip)>& read_strip,
    const std::function<void()>& release_source,
    bool source_opaque, unsigned orientation) {
    constexpr float sample_max = std::numeric_limits<Sample>::max();
    constexpr auto base_type = sizeof(Sample) == 1 ? JXL_TYPE_UINT8 : JXL_TYPE_UINT16;
    const size_t pixels = size_t(w) * h;
    const unsigned jobs = hdr_pixel_jobs(pixels);
    const bool rgb_map = quality.gain_map_rgb();
    const unsigned map_channels = rgb_map ? 3u : 1u;
    const float yr = gamut == UHDR_CG_DISPLAY_P3 ? 0.2289746f : gamut == UHDR_CG_BT_2100 ? 0.2627f : 0.2126f;
    const float yb = gamut == UHDR_CG_DISPLAY_P3 ? 0.0792869f : gamut == UHDR_CG_BT_2100 ? 0.0593f : 0.0722f;
    const float yg = 1.f - yr - yb;
    const auto& lin_lut = sdr_lin_lut<Sample>();
    const auto& log2_lut = sdr_log2_lut<Sample>();

    unsigned scale = quality.jxl_gain_map_scale();
    unsigned map_w = 1 + (w - 1) / scale;
    unsigned map_h = 1 + (h - 1) / scale;
    while (map_w > (1u << 18) || map_h > (1u << 18) || uint64_t(map_w) * map_h > (1u << 28)) {
        scale *= 2;
        map_w = 1 + (w - 1) / scale;
        map_h = 1 + (h - 1) / scale;
    }
    const size_t map_pixels = size_t(map_w) * map_h;
    const unsigned storage_depth = quality.jxl_gain_map_depth();
    const bool eight_bit = storage_depth == 8;
    const unsigned align = (scale % 2 == 0) ? scale : scale * 2;
    const unsigned strip_rows = std::max(align, (256u / align) * align);

    const bool omit_alpha = source_opaque || quality.remove_alpha;
    const unsigned base_channels = omit_alpha ? 3u : 4u;
    const unsigned out_w = (orientation >= 5) ? h : w;
    const unsigned out_h = (orientation >= 5) ? w : h;

    std::vector<Sample> base(pixels * base_channels);
    std::array<GainMapRange, 8> ranges{};
    std::vector<float> hdr_strip, sdr_strip;

    auto log_gain_rgb_at = [&](const float* hdr_px, const Sample* base_px, unsigned c) {
        const float alt = bounded_linear(hdr_px[c], kMaxLinear);
        return std::log2(alt + kJxlGainOffset) - log2_lut[base_px[c]];
    };
    auto log_gain_mono_at = [&](const float* hdr_px, const Sample* base_px) {
        const float alt = yr * bounded_linear(hdr_px[0], kMaxLinear) +
                          yg * bounded_linear(hdr_px[1], kMaxLinear) +
                          yb * bounded_linear(hdr_px[2], kMaxLinear);
        const float sdr = yr * lin_lut[base_px[0]] +
                          yg * lin_lut[base_px[1]] +
                          yb * lin_lut[base_px[2]];
        return std::log2((alt + kJxlGainOffset) / (sdr + kJxlGainOffset));
    };

    const bool one_pass = (scale >= 2);
    const bool direct_orient = one_pass && (orientation != 1);
    std::vector<float> log_gain_avg;
    if (one_pass) log_gain_avg.assign(map_pixels * map_channels, 0.f);

    for (unsigned y0 = 0; y0 < h; y0 += strip_rows) {
        const unsigned rows = std::min(strip_rows, h - y0);
        if (!read_strip(y0, rows, hdr_strip, &sdr_strip)) return -68;
        const size_t strip_pixels = size_t(w) * rows;
        const unsigned strip_jobs = hdr_pixel_jobs(strip_pixels);
        if (one_pass) {
            const unsigned my0 = y0 / scale;
            const unsigned my1 = std::min(map_h, (y0 + rows + scale - 1) / scale);
            const unsigned map_rows = my1 - my0;
            hdr_parallel_pixels(map_rows, strip_jobs, [&](size_t begin, size_t end, unsigned job) {
                auto& range = ranges[job];
                for (unsigned dmy = unsigned(begin); dmy < end; ++dmy) {
                    const unsigned my = my0 + dmy;
                    const unsigned sy = my * scale;
                    const unsigned sy_end = std::min(sy + scale, y0 + rows);
                    for (unsigned mx = 0; mx < map_w; ++mx) {
                        const unsigned sx = mx * scale;
                        const unsigned sx_end = std::min(sx + scale, w);
                        std::array<float, 3> sum{};
                        unsigned count = 0;
                        for (unsigned row = sy; row < sy_end; ++row) {
                            const unsigned dy_s = row - y0;
                            const size_t strip_row = size_t(dy_s) * w;
                            for (unsigned col = sx; col < sx_end; ++col) {
                                unsigned bx = col, by = row;
                                if (direct_orient) map_oriented_coord(col, row, w, h, orientation, bx, by);
                                const size_t gi = (size_t(by) * out_w + bx) * base_channels;
                                const size_t si = (strip_row + col) * 4;
                                const float* hdr_px = hdr_strip.data() + si;
                                const float* sdr_px = sdr_strip.data() + si;
                                Sample* base_px = base.data() + gi;
                                Sample packed_alpha = sample_max;
                                if (!omit_alpha) {
                                    const float alpha = bounded_linear(hdr_px[3], 1.f);
                                    packed_alpha = round_nonneg<Sample>(alpha * sample_max);
                                    if (packed_alpha != sample_max) range.opaque = false;
                                    base_px[3] = packed_alpha;
                                }
                                for (unsigned c = 0; c < 3; ++c) {
                                    base_px[c] = round_nonneg<Sample>(srgb_oetf(sdr_px[c]) * sample_max);
                                    if (!packed_alpha) continue;
                                    range.peak = std::max(range.peak, bounded_linear(hdr_px[c], kMaxLinear));
                                }
                                if (!packed_alpha) continue;
                                if (rgb_map) {
                                    for (unsigned c = 0; c < 3; ++c) {
                                        const float gain = log_gain_rgb_at(hdr_px, base_px, c);
                                        range.min[c] = std::min(range.min[c], gain);
                                        range.max[c] = std::max(range.max[c], gain);
                                        sum[c] += gain;
                                    }
                                } else {
                                    const float gain = log_gain_mono_at(hdr_px, base_px);
                                    range.min[0] = std::min(range.min[0], gain);
                                    range.max[0] = std::max(range.max[0], gain);
                                    sum[0] += gain;
                                }
                                ++count;
                            }
                        }
                        const size_t mi = (size_t(my) * map_w + mx) * map_channels;
                        for (unsigned c = 0; c < map_channels; ++c) {
                            log_gain_avg[mi + c] = count ? sum[c] / count : 0.f;
                        }
                    }
                }
            });
        } else {
            hdr_parallel_pixels(rows, strip_jobs, [&](size_t begin, size_t end, unsigned job) {
                auto& range = ranges[job];
                for (unsigned dy = unsigned(begin); dy < end; ++dy) {
                    const size_t global_row = size_t(y0 + dy) * w;
                    const size_t strip_row = size_t(dy) * w;
                    for (unsigned x = 0; x < w; ++x) {
                        const size_t gi = (global_row + x) * base_channels;
                        const size_t si = (strip_row + x) * 4;
                        const float* hdr_px = hdr_strip.data() + si;
                        const float* sdr_px = sdr_strip.data() + si;
                        Sample* base_px = base.data() + gi;
                        Sample packed_alpha = sample_max;
                        if (!omit_alpha) {
                            const float alpha = bounded_linear(hdr_px[3], 1.f);
                            packed_alpha = round_nonneg<Sample>(alpha * sample_max);
                            if (packed_alpha != sample_max) range.opaque = false;
                            base_px[3] = packed_alpha;
                        }
                        for (unsigned c = 0; c < 3; ++c) {
                            base_px[c] = round_nonneg<Sample>(srgb_oetf(sdr_px[c]) * sample_max);
                            if (!packed_alpha) continue;
                            range.peak = std::max(range.peak, bounded_linear(hdr_px[c], kMaxLinear));
                            if (rgb_map) {
                                const float gain = log_gain_rgb_at(hdr_px, base_px, c);
                                range.min[c] = std::min(range.min[c], gain);
                                range.max[c] = std::max(range.max[c], gain);
                            }
                        }
                        if (!rgb_map && packed_alpha) {
                            const float gain = log_gain_mono_at(hdr_px, base_px);
                            range.min[0] = std::min(range.min[0], gain);
                            range.max[0] = std::max(range.max[0], gain);
                        }
                    }
                }
            });
        }
    }

    if (one_pass) {
        std::vector<float>().swap(hdr_strip);
        std::vector<float>().swap(sdr_strip);
        if (release_source) release_source();
    } else {
        std::vector<float>().swap(sdr_strip);
    }

    auto range = ranges[0];
    for (unsigned job = 1; job < 8; ++job) {
        for (unsigned c = 0; c < map_channels; ++c) {
            range.min[c] = std::min(range.min[c], ranges[job].min[c]);
            range.max[c] = std::max(range.max[c], ranges[job].max[c]);
        }
        range.peak = std::max(range.peak, ranges[job].peak);
        range.opaque = range.opaque && ranges[job].opaque;
    }
    if (!rgb_map) {
        range.min[1] = range.min[2] = range.min[0];
        range.max[1] = range.max[2] = range.max[0];
    }
    constexpr uint32_t denominator = 65536;
    ultrahdr::uhdr_gainmap_metadata_frac metadata{};
    metadata.useBaseColorSpace = true;
    metadata.baseHdrHeadroomD = 1;
    metadata.alternateHdrHeadroomN = static_cast<uint32_t>(std::lround(std::log2(range.peak) * denominator));
    metadata.alternateHdrHeadroomD = denominator;
    for (unsigned c = 0; c < 3; ++c) {
        metadata.gainMapMinN[c] = static_cast<int32_t>(std::floor(range.min[c] * denominator));
        metadata.gainMapMaxN[c] = static_cast<int32_t>(std::ceil(range.max[c] * denominator));
        metadata.gainMapMinD[c] = metadata.gainMapMaxD[c] = denominator;
        metadata.gainMapGammaN[c] = metadata.gainMapGammaD[c] = 1;
        metadata.baseOffsetN[c] = metadata.alternateOffsetN[c] = 1;
        metadata.baseOffsetD[c] = metadata.alternateOffsetD[c] = 64;
        range.min[c] = float(metadata.gainMapMinN[c]) / denominator;
        range.max[c] = float(metadata.gainMapMaxN[c]) / denominator;
    }
    std::vector<uint8_t> metadata_bytes;
    if (metadata.encodeGainmapMetadata(&metadata, metadata_bytes).error_code != UHDR_CODEC_OK) return -68;

    std::vector<uint8_t> gain8(eight_bit ? map_pixels * map_channels : 0);
    std::vector<uint16_t> gain16(eight_bit ? 0 : map_pixels * map_channels);
    if (one_pass) {
        hdr_parallel_pixels(map_pixels, hdr_pixel_jobs(map_pixels), [&](size_t begin, size_t end, unsigned) {
            for (size_t i = begin; i < end; ++i) {
                for (unsigned c = 0; c < map_channels; ++c) {
                    const float avg = log_gain_avg[i * map_channels + c];
                    const float span = range.max[c] - range.min[c];
                    const float code = span > 0.f ? std::clamp((avg - range.min[c]) / span, 0.f, 1.f) : 0.f;
                    if (eight_bit) gain8[i * map_channels + c] = round_nonneg<uint8_t>(code * 255.f);
                    else gain16[i * map_channels + c] = round_nonneg<uint16_t>(code * 65535.f);
                }
            }
        });
        std::vector<float>().swap(log_gain_avg);
    } else {
        for (unsigned y0 = 0; y0 < h; y0 += strip_rows) {
            const unsigned rows = std::min(strip_rows, h - y0);
            if (!read_strip(y0, rows, hdr_strip, nullptr)) return -68;
            const size_t strip_pixels = size_t(w) * rows;
            hdr_parallel_pixels(rows, hdr_pixel_jobs(strip_pixels), [&](size_t begin, size_t end, unsigned) {
                for (unsigned dy = unsigned(begin); dy < end; ++dy) {
                    const size_t global_row = size_t(y0 + dy) * w;
                    const size_t strip_row = size_t(dy) * w;
                    for (unsigned x = 0; x < w; ++x) {
                        const size_t i = global_row + x;
                        const size_t gi = i * base_channels;
                        const size_t si = (strip_row + x) * 4;
                        const bool active = omit_alpha || base[gi + 3] != 0;
                        for (unsigned c = 0; c < map_channels; ++c) {
                            float avg = 0.f;
                            if (active) {
                                avg = rgb_map ? log_gain_rgb_at(hdr_strip.data() + si, base.data() + gi, c)
                                              : log_gain_mono_at(hdr_strip.data() + si, base.data() + gi);
                            }
                            const float span = range.max[c] - range.min[c];
                            const float code = span > 0.f ? std::clamp((avg - range.min[c]) / span, 0.f, 1.f) : 0.f;
                            if (eight_bit) gain8[i * map_channels + c] = round_nonneg<uint8_t>(code * 255.f);
                            else gain16[i * map_channels + c] = round_nonneg<uint16_t>(code * 65535.f);
                        }
                    }
                }
            });
        }
        std::vector<float>().swap(hdr_strip);
        if (release_source) release_source();
    }

    if (orientation != 1) {
        if (!one_pass) {
            unsigned bw = w, bh = h;
            orient_image(base, bw, bh, orientation, base_channels);
        }
        if (eight_bit) orient_image(gain8, map_w, map_h, orientation, map_channels);
        else orient_image(gain16, map_w, map_h, orientation, map_channels);
    }

    const float gm_distance = quality.gain_map.distance >= 0.f ? quality.gain_map.distance
        : (quality.gain_map.quality > 0 ? JxlEncoderDistanceFromQuality(float(quality.gain_map.quality))
                                        : quality.jxl_gain_map_preset_distance());
    const jxrc::GainMapJxlMode effective_mode = gm_distance == 0.f ? jxrc::GainMapJxlMode::modular
        : (quality.gain_map.jxl_mode == jxrc::GainMapJxlMode::automatic ? jxrc::GainMapJxlMode::xyb_vardct
                                                                         : quality.gain_map.jxl_mode);
    StillEncodeQuality gain_quality(gm_distance > 0.f ? 4 : 0);
    gain_quality.custom_distance = gm_distance;
    StillSourceColor gain_color;
    gain_color.channels = map_channels;
    gain_color.gray = !rgb_map;
    gain_color.bits = storage_depth;
    gain_color.transfer = (gm_distance > 0.f && effective_mode == jxrc::GainMapJxlMode::xyb_vardct)
        ? JXL_TRANSFER_FUNCTION_SRGB : JXL_TRANSFER_FUNCTION_LINEAR;
    JxlGainMapBundle bundle{};
    bundle.gain_map_metadata_size = static_cast<uint16_t>(metadata_bytes.size());
    bundle.gain_map_metadata = metadata_bytes.data();
    bundle.alt_icc = metadata_bytes.data();
    bundle.gain_map = metadata_bytes.data();
    bundle.has_color_encoding = JXL_TRUE;
    bundle.color_encoding.color_space = JXL_COLOR_SPACE_RGB;
    bundle.color_encoding.white_point = JXL_WHITE_POINT_D65;
    bundle.color_encoding.primaries = gamut == UHDR_CG_BT_2100 ? JXL_PRIMARIES_2100 :
        gamut == UHDR_CG_DISPLAY_P3 ? JXL_PRIMARIES_P3 : JXL_PRIMARIES_SRGB;
    bundle.color_encoding.transfer_function = JXL_TRANSFER_FUNCTION_PQ;
    bundle.color_encoding.rendering_intent = JXL_RENDERING_INTENT_RELATIVE;
    size_t header_size = 0;
    if (!JxlGainMapGetBundleSize(&bundle, &header_size)) return -68;
    std::vector<uint8_t> box(header_size);
    if (!JxlGainMapWriteBundle(&bundle, box.data(), box.size(), nullptr)) return -68;
    const int rc = encode_jxl_pixels(map_w, map_h, eight_bit ? JxlPixels(gain8) : JxlPixels(gain16), UHDR_CG_BT_709, nullptr, gain_quality,
        eight_bit ? JXL_TYPE_UINT8 : JXL_TYPE_UINT16, static_cast<JxlTransferFunction>(gain_color.transfer),
        kSdrWhiteNits, &gain_color, nullptr, &box, effective_mode);
    if (rc != 0) return rc;
    const size_t stream_size = box.size() - header_size;
    if (stream_size < 2 || stream_size > UINT32_MAX ||
        box[header_size] != 0xff || box[header_size+1] != 0x0a) return -68;

    StillSourceColor base_color;
    const StillSourceColor* base_color_ptr = nullptr;
    if (omit_alpha) {
        base_color.channels = 3;
        base_color.bits = sizeof(Sample) * 8;
        base_color.primaries = gamut == UHDR_CG_BT_2100 ? 9 : gamut == UHDR_CG_DISPLAY_P3 ? 12 : 1;
        base_color.transfer = JXL_TRANSFER_FUNCTION_SRGB;
        base_color.intensity_target = kSdrWhiteNits;
        base_color_ptr = &base_color;
    } else if (range.opaque) {
        for (size_t i = 0; i < pixels; ++i) {
            base[i*3+0] = base[i*4+0];
            base[i*3+1] = base[i*4+1];
            base[i*3+2] = base[i*4+2];
        }
        base.resize(pixels * 3);
        base.shrink_to_fit();
        base_color.channels = 3;
        base_color.bits = sizeof(Sample) * 8;
        base_color.primaries = gamut == UHDR_CG_BT_2100 ? 9 : gamut == UHDR_CG_DISPLAY_P3 ? 12 : 1;
        base_color.transfer = JXL_TRANSFER_FUNCTION_SRGB;
        base_color.intensity_target = kSdrWhiteNits;
        base_color_ptr = &base_color;
    }
    return encode_jxl_pixels(out_w, out_h, JxlPixels(base), gamut, path, quality, base_type,
        JXL_TRANSFER_FUNCTION_SRGB, kSdrWhiteNits, base_color_ptr, &box);
}
} // namespace

int encode_jxl_gain_map(unsigned w, unsigned h, const float* rgba, uhdr_color_gamut_t gamut,
                        const char* path, StillEncodeQuality quality, const float* sdr_base,
                        const uint16_t* sdr_base_f16, std::vector<uint16_t>* mutable_sdr_base_f16) {
    if (!rgba || !path || !fits_working_image(w,h)) return -60;
    if (quality.source_bits > 8) return encode_jxl_with_gain_map<uint16_t>(w, h, rgba, gamut, path, quality, sdr_base, sdr_base_f16, mutable_sdr_base_f16);
    return encode_jxl_with_gain_map<uint8_t>(w, h, rgba, gamut, path, quality, sdr_base, sdr_base_f16, mutable_sdr_base_f16);
}

int encode_jxl_gain_map_streaming(
    unsigned w, unsigned h, uhdr_color_gamut_t gamut, const char* path,
    StillEncodeQuality quality,
    const std::function<bool(unsigned y0, unsigned rows, std::vector<float>& hdr_strip, std::vector<float>* sdr_strip)>& read_strip,
    const std::function<void()>& release_source,
    bool source_opaque, unsigned orientation) {
    if (!path || !read_strip || !fits_working_image(w, h)) return -60;
    if (quality.source_bits > 8) return encode_jxl_with_gain_map_streaming<uint16_t>(w, h, gamut, path, quality, read_strip, release_source, source_opaque, orientation);
    return encode_jxl_with_gain_map_streaming<uint8_t>(w, h, gamut, path, quality, read_strip, release_source, source_opaque, orientation);
}

int encode_jxl_hdr_streaming(
    unsigned w, unsigned h, uhdr_color_gamut_t gamut, const char* path,
    StillEncodeQuality quality, bool pq, bool hlg,
    const std::function<bool(unsigned y0, unsigned rows, std::vector<float>& hdr_strip)>& read_strip,
    const std::function<void()>& release_source,
    bool source_opaque, unsigned orientation) {
    if (!path || !read_strip || !fits_working_image(w, h) || (pq == hlg)) return -60;
    const size_t pixels = size_t(w) * h;
    const bool omit_alpha = source_opaque || quality.remove_alpha;
    const unsigned out_ch = omit_alpha ? 3u : 4u;
    std::vector<uint16_t> encoded(pixels * out_ch);
    std::vector<float> hdr_strip;
    constexpr unsigned strip_rows = 256u;

    std::array<float, 8> peaks{};
    std::array<uint8_t, 8> opaque_flags{};
    opaque_flags.fill(1);

    for (unsigned y0 = 0; y0 < h; y0 += strip_rows) {
        const unsigned rows = std::min(strip_rows, h - y0);
        if (!read_strip(y0, rows, hdr_strip)) return -68;
        const size_t strip_pixels = size_t(w) * rows;
        hdr_parallel_pixels(rows, hdr_pixel_jobs(strip_pixels), [&](size_t begin, size_t end, unsigned job) {
            float local_peak = peaks[job];
            uint8_t local_opaque = opaque_flags[job];
            for (unsigned dy = unsigned(begin); dy < end; ++dy) {
                const size_t strip_row = size_t(dy) * w;
                const size_t global_row = size_t(y0 + dy) * w;
                for (unsigned x = 0; x < w; ++x) {
                    const size_t si = (strip_row + x) * 4;
                    const size_t gi = (global_row + x) * out_ch;
                    if (pq) {
                        for (unsigned c = 0; c < 3; ++c) {
                            float v = hdr_strip[si + c];
                            if (!std::isfinite(v)) v = 0.f;
                            else local_peak = std::max(local_peak, v);
                            v = std::clamp(v, 0.f, kMaxLinear);
                            const float code = linear_to_pq_code(v);
                            encoded[gi + c] = static_cast<uint16_t>(std::lround(std::clamp(code, 0.f, 1.f) * 65535.f));
                        }
                    } else {
                        float r = hdr_strip[si], g = hdr_strip[si + 1], b = hdr_strip[si + 2];
                        linear_to_hlg_rgb(r, g, b, gamut);
                        encoded[gi]     = static_cast<uint16_t>(std::lround(r * 65535.f));
                        encoded[gi + 1] = static_cast<uint16_t>(std::lround(g * 65535.f));
                        encoded[gi + 2] = static_cast<uint16_t>(std::lround(b * 65535.f));
                    }
                    if (!omit_alpha) {
                        const float raw_a = hdr_strip[si + 3];
                        if (!std::isfinite(raw_a) || raw_a < 1.f) local_opaque = 0;
                        const float a = std::isfinite(raw_a) ? std::clamp(raw_a, 0.f, 1.f) : 0.f;
                        encoded[gi + 3] = static_cast<uint16_t>(std::lround(a * 65535.f));
                    }
                }
            }
            peaks[job] = local_peak;
            opaque_flags[job] = local_opaque;
        });
    }

    std::vector<float>().swap(hdr_strip);
    if (release_source) release_source();

    bool final_opaque = omit_alpha;
    if (!omit_alpha) {
        bool all_opaque = true;
        for (uint8_t flag : opaque_flags) {
            if (!flag) { all_opaque = false; break; }
        }
        if (all_opaque) {
            for (size_t i = 0; i < pixels; ++i) {
                encoded[i * 3 + 0] = encoded[i * 4 + 0];
                encoded[i * 3 + 1] = encoded[i * 4 + 1];
                encoded[i * 3 + 2] = encoded[i * 4 + 2];
            }
            encoded.resize(pixels * 3);
            final_opaque = true;
        }
    }

    unsigned ew = w, eh = h;
    if (orientation >= 2 && orientation <= 8) {
        orient_image(encoded, ew, eh, orientation, final_opaque ? 3u : 4u);
    }

    const float found_peak = *std::max_element(peaks.begin(), peaks.end());
    const float intensity = hlg ? 1000.f : std::clamp(found_peak * kSdrWhiteNits, 1.f, kMaxNits);
    return encode_jxl_pixels(ew, eh, JxlPixels(encoded), gamut, path, quality,
        JXL_TYPE_UINT16, pq ? JXL_TRANSFER_FUNCTION_PQ : JXL_TRANSFER_FUNCTION_HLG,
        intensity, nullptr, nullptr, nullptr, jxrc::GainMapJxlMode::automatic, final_opaque);
}

int encode_jxl_sdr_streaming(
    unsigned w, unsigned h, uhdr_color_gamut_t gamut, const char* path,
    StillEncodeQuality quality,
    const std::function<bool(unsigned y0, unsigned rows, std::vector<float>& strip)>& read_strip,
    const std::function<void()>& release_source,
    bool source_opaque, unsigned orientation) {
    if (!path || !read_strip || !fits_working_image(w, h)) return -60;
    const size_t pixels = size_t(w) * h;
    const bool sixteen = quality.source_bits > 8;
    const bool omit_alpha = source_opaque || quality.remove_alpha;
    const unsigned out_ch = omit_alpha ? 3u : 4u;
    constexpr unsigned strip_rows = 256u;

    auto run = [&](auto& encoded, unsigned maximum, JxlDataType jxl_type) -> int {
        using Sample = typename std::decay_t<decltype(encoded)>::value_type;
        std::vector<float> strip;
        std::array<uint8_t, 8> opaque_flags{};
        opaque_flags.fill(1);
        for (unsigned y0 = 0; y0 < h; y0 += strip_rows) {
            const unsigned rows = std::min(strip_rows, h - y0);
            if (!read_strip(y0, rows, strip)) return -68;
            hdr_parallel_pixels(rows, hdr_pixel_jobs(size_t(w) * rows), [&](size_t begin, size_t end, unsigned job) {
                uint8_t local_opaque = opaque_flags[job];
                for (unsigned dy = unsigned(begin); dy < end; ++dy) {
                    const size_t strip_row = size_t(dy) * w;
                    const size_t global_row = size_t(y0 + dy) * w;
                    for (unsigned x = 0; x < w; ++x) {
                        const size_t si = (strip_row + x) * 4;
                        const size_t gi = (global_row + x) * out_ch;
                        for (unsigned c = 0; c < 3; ++c) {
                            float v = strip[si + c];
                            if (!std::isfinite(v)) v = 0.f;
                            encoded[gi + c] = static_cast<Sample>(std::lround(still_gamma::encode(v, quality.image_gamma) * maximum));
                        }
                        if (!omit_alpha) {
                            const float raw_a = strip[si + 3];
                            if (!std::isfinite(raw_a) || raw_a < 1.f) local_opaque = 0;
                            const float a = std::isfinite(raw_a) ? std::clamp(raw_a, 0.f, 1.f) : 0.f;
                            encoded[gi + 3] = static_cast<Sample>(std::lround(a * maximum));
                        }
                    }
                }
                opaque_flags[job] = local_opaque;
            });
        }
        std::vector<float>().swap(strip);
        if (release_source) release_source();

        bool final_opaque = omit_alpha;
        if (!omit_alpha) {
            bool all_opaque = true;
            for (uint8_t flag : opaque_flags) {
                if (!flag) { all_opaque = false; break; }
            }
            if (all_opaque) {
                for (size_t i = 0; i < pixels; ++i) {
                    encoded[i * 3 + 0] = encoded[i * 4 + 0];
                    encoded[i * 3 + 1] = encoded[i * 4 + 1];
                    encoded[i * 3 + 2] = encoded[i * 4 + 2];
                }
                encoded.resize(pixels * 3);
                final_opaque = true;
            }
        }
        unsigned ew = w, eh = h;
        if (orientation >= 2 && orientation <= 8) {
            orient_image(encoded, ew, eh, orientation, final_opaque ? 3u : 4u);
        }
        return encode_jxl_pixels(ew, eh, JxlPixels(encoded), gamut, path, quality, jxl_type,
            JXL_TRANSFER_FUNCTION_SRGB, kSdrWhiteNits, nullptr, nullptr, nullptr,
            jxrc::GainMapJxlMode::automatic, final_opaque);
    };

    if (sixteen) {
        std::vector<uint16_t> encoded(pixels * out_ch);
        return run(encoded, 65535u, JXL_TYPE_UINT16);
    }
    std::vector<uint8_t> encoded(pixels * out_ch);
    return run(encoded, 255u, JXL_TYPE_UINT8);
}
