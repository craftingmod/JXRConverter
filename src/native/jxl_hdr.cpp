#include "image_orientation.h"
#include "codec_api.h"
#include "regular_decode.h"
#include "animation_decode.h"
#include <stdexcept>
#include "image_size.h"
#include "working_pixels.h"
// Derived from LocalViewer; see NOTICE and COPYING. Android entry points removed.
/*
 * JPEG XL → one linear RGBA_F16 working contract via libjxl's CMS.
 *
 * libjxl's CMS owns XYB and HDR transfer conversion. Original-profile/modular
 * frames retain source samples: use the HDR CMS explicitly, skcms for SDR ICC,
 * or an identity path for a matching linear profile. Never apply a second EOTF.
 *
 * JNI: com.hippo.ehviewer.jni.HdrConvertKt.convertJxlBytesToUltraHdr
 */






#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <vector>

#include <jxl/cms.h>
#include <jxl/color_encoding.h>
#include <jxl/decode.h>
#include <jxl/decode_cxx.h>
#include <jxl/gain_map.h>
#include <jxl/resizable_parallel_runner_cxx.h>

#include <avif/avif.h>
#include "gain_map.h"
#include "hdr_encode.h"
#include "hdr_parallel.h"
#include "linear_color_profile.h"
#include "reader_pixels.h"
#include "skcms.h"
#include "ultrahdr_api.h"
#include "ultrahdr/gainmapmetadata.h"
#include "ultrahdr/icc.h"

#ifdef ALOGE
#undef ALOGE
#endif
#ifdef ALOGI
#undef ALOGI
#endif
#define LOG_TAG "JxlHdr"
#define ALOGE(...) ((void)0)
#define ALOGI(...) ((void)0)

namespace {

void set_linear_rgb(JxlColorEncoding* enc, JxlPrimaries primaries) {
    *enc = {};
    enc->color_space = JXL_COLOR_SPACE_RGB;
    enc->white_point = JXL_WHITE_POINT_D65;
    enc->primaries = primaries;
    enc->transfer_function = JXL_TRANSFER_FUNCTION_LINEAR;
    enc->rendering_intent = JXL_RENDERING_INTENT_RELATIVE;
}

/** Build the linear RGB profile matching the gamut handed to the shared encoder/packer. */
bool make_linear_output_profile(uhdr_color_gamut_t cg, skcms_ICCProfile* profile) {
    if (!profile) return false;
    skcms_Init(profile);
    skcms_SetTransferFunction(profile, skcms_Identity_TransferFunction());

    skcms_Matrix3x3 to_xyz_d50{};
    bool have_matrix = false;
    if (cg == UHDR_CG_BT_709) {
        const skcms_ICCProfile* srgb = skcms_sRGB_profile();
        if (srgb && srgb->has_toXYZD50) {
            to_xyz_d50 = srgb->toXYZD50;
            have_matrix = true;
        }
    } else if (cg == UHDR_CG_DISPLAY_P3) {
        have_matrix = skcms_PrimariesToXYZD50(0.680f, 0.320f, 0.265f, 0.690f, 0.150f,
                                               0.060f, 0.3127f, 0.3290f, &to_xyz_d50);
    } else if (cg == UHDR_CG_BT_2100) {
        have_matrix = skcms_PrimariesToXYZD50(0.708f, 0.292f, 0.170f, 0.797f, 0.131f,
                                               0.046f, 0.3127f, 0.3290f, &to_xyz_d50);
    }
    if (!have_matrix) return false;
    skcms_SetXYZD50(profile, &to_xyz_d50);
    return skcms_MakeUsableAsDestination(profile);
}

/**
 * libjxl 0.11.1 does not run its requested output CMS stage for modular / lossless
 * codestreams (`uses_original_profile=true`): their color transform is kNone, so
 * float output remains in the original encoded transfer function. Run the same
 * source ICC to linear-working-gamut conversion explicitly for those frames.
 */
bool transform_original_profile_to_linear(std::vector<float>& rgba, size_t npx,
                                          const std::vector<uint8_t>& source_icc,
                                          uhdr_color_gamut_t cg) {
    if (npx == 0 || rgba.size() < npx * 4 || source_icc.empty()) return false;

    skcms_ICCProfile src{};
    if (!skcms_Parse(source_icc.data(), source_icc.size(), &src)) {
        ALOGE("JXL original ICC parse failed (%zu B)", source_icc.size());
        return false;
    }
    skcms_ICCProfile dst{};
    if (!make_linear_output_profile(cg, &dst)) {
        ALOGE("JXL linear destination profile failed cg=%d", (int)cg);
        return false;
    }
    if (!transform_linear_rgba(rgba.data(), npx, src, dst)) {
        ALOGE("JXL original-profile CMS transform failed cg=%d", (int)cg);
        return false;
    }
    ALOGI("JXL original-profile CMS applied (%zu B) cg=%d", source_icc.size(), (int)cg);
    return true;
}

/**
 * libjxl's HDR ICC may contain an SDR display fallback. Its CMS recognizes CICP
 * and applies PQ/HLG without that fallback, unlike a plain skcms ICC transform.
 * Process small RGB batches in place so this needs no second complete frame.
 */
bool transform_original_hdr_to_linear(std::vector<float>& rgba, size_t pixels,
                                      const std::vector<uint8_t>& source_icc,
                                      uhdr_color_gamut_t cg, size_t channels, float intensity) {
    auto destination = ultrahdr::IccHelper::writeIccProfile(UHDR_CT_LINEAR, cg);
    const auto* cms = JxlGetDefaultCms();
    if (!destination || destination->getLength() <= ultrahdr::kICCIdentifierSize || !cms || source_icc.empty()) return false;
    JxlColorProfile input{}, output{};
    input.icc = {source_icc.data(), source_icc.size()};
    input.num_channels = channels;
    output.icc = {static_cast<const uint8_t*>(destination->getData()) + ultrahdr::kICCIdentifierSize,
                  destination->getLength() - ultrahdr::kICCIdentifierSize};
    output.num_channels = 3;
    constexpr size_t batch = 4096;
    const unsigned jobs = hdr_pixel_jobs(pixels);
    void* transform = cms->init(cms->init_data, jobs, batch, &input, &output, intensity);
    if (!transform) return false;
    std::unique_ptr<void, jpegxl_cms_destroy_func> owner(transform, cms->destroy);
    std::atomic<bool> success{true};
    hdr_parallel_pixels(pixels, jobs, [&](size_t begin, size_t end, unsigned job) {
        float* src = cms->get_src_buf(transform, job);
        float* dst = cms->get_dst_buf(transform, job);
        for (size_t first = begin; first < end; first += batch) {
            const size_t count = std::min(batch, end - first);
            for (size_t i = 0; i < count; ++i) {
                for (size_t c = 0; c < channels; ++c) src[i * channels + c] = rgba[(first + i) * 4 + c];
            }
            if (!cms->run(transform, job, src, dst, count)) { success = false; break; }
            for (size_t i = 0; i < count; ++i) {
                for (size_t c = 0; c < 3; ++c) rgba[(first + i) * 4 + c] = dst[i * 3 + c];
            }
        }
    });
    return success;
}

/** Pick a known linear destination; [out_cg] always names the resulting samples. */
void choose_linear_output(const JxlColorEncoding* src, bool have_src, bool is_pq, bool is_hlg,
                          JxlColorEncoding* out, uhdr_color_gamut_t* out_cg) {
    if (is_pq || is_hlg || (have_src && src->primaries == JXL_PRIMARIES_2100)) {
        set_linear_rgb(out, JXL_PRIMARIES_2100);
        *out_cg = UHDR_CG_BT_2100;
    } else if (have_src && src->primaries == JXL_PRIMARIES_P3) {
        set_linear_rgb(out, JXL_PRIMARIES_P3);
        *out_cg = UHDR_CG_DISPLAY_P3;
    } else if (have_src && src->primaries == JXL_PRIMARIES_SRGB) {
        set_linear_rgb(out, JXL_PRIMARIES_SRGB);
        *out_cg = UHDR_CG_BT_709;
    } else {
        // ICC-only/custom content gets a wide linear intermediate. The CMS does
        // the conversion, so tagging it BT.2020 is accurate rather than a hint.
        set_linear_rgb(out, JXL_PRIMARIES_2100);
        *out_cg = UHDR_CG_BT_2100;
    }
}

// A structured linear profile already in our chosen working gamut is an
// identity transform. Going through quantized ICC matrices adds color error
// and a complete CMS pass, especially for our lossless linear F16 exports.
bool is_linear_working_encoding(const JxlColorEncoding& src, uhdr_color_gamut_t cg) {
    if (src.color_space != JXL_COLOR_SPACE_RGB || src.white_point != JXL_WHITE_POINT_D65 ||
        src.transfer_function != JXL_TRANSFER_FUNCTION_LINEAR) return false;
    return (src.primaries == JXL_PRIMARIES_SRGB && cg == UHDR_CG_BT_709) ||
        (src.primaries == JXL_PRIMARIES_P3 && cg == UHDR_CG_DISPLAY_P3) ||
        (src.primaries == JXL_PRIMARIES_2100 && cg == UHDR_CG_BT_2100);
}

struct ParsedJxlGainMap {
    std::vector<uint8_t> box;
    JxlGainMapBundle bundle{};
    ultrahdr::uhdr_gainmap_metadata_frac meta{};
};

bool extract_jxl_gain_map_box(const uint8_t* data, size_t size, std::vector<uint8_t>& box) {
    box.clear();
    if (!data || size < 12 || std::memcmp(data, "\0\0\0\x0cJXL \r\n\x87\n", 12)) return false;
    auto dec = JxlDecoderMake(nullptr);
    if (!dec || JxlDecoderSetDecompressBoxes(dec.get(), JXL_TRUE) != JXL_DEC_SUCCESS ||
        JxlDecoderSubscribeEvents(dec.get(), JXL_DEC_BOX | JXL_DEC_BOX_COMPLETE) != JXL_DEC_SUCCESS) {
        return false;
    }
    JxlDecoderSetInput(dec.get(), data, size);
    JxlDecoderCloseInput(dec.get());
    bool collecting = false;
    for (;;) {
        const auto status = JxlDecoderProcessInput(dec.get());
        if (status == JXL_DEC_BOX) {
            JxlBoxType type{};
            if (JxlDecoderGetBoxType(dec.get(), type, JXL_TRUE) == JXL_DEC_SUCCESS && !std::memcmp(type, "jhgm", 4)) {
                box.resize(64u * 1024u);
                collecting = JxlDecoderSetBoxBuffer(dec.get(), box.data(), box.size()) == JXL_DEC_SUCCESS;
            }
        } else if (status == JXL_DEC_BOX_NEED_MORE_OUTPUT && collecting) {
            const size_t used = box.size() - JxlDecoderReleaseBoxBuffer(dec.get());
            if (box.size() >= 64u * 1024u * 1024u) {
                box.clear();
                return false;
            }
            box.resize(box.size() * 2u);
            collecting = JxlDecoderSetBoxBuffer(dec.get(), box.data() + used, box.size() - used) == JXL_DEC_SUCCESS;
            if (!collecting) {
                box.clear();
                return false;
            }
        } else if (status == JXL_DEC_BOX_COMPLETE && collecting) {
            box.resize(box.size() - JxlDecoderReleaseBoxBuffer(dec.get()));
            return !box.empty();
        } else if (status == JXL_DEC_SUCCESS || status == JXL_DEC_ERROR || status == JXL_DEC_NEED_MORE_INPUT) {
            break;
        }
    }
    box.clear();
    return false;
}

bool parse_jxl_gain_map(const uint8_t* data, size_t size, ParsedJxlGainMap& parsed) {
    if (!extract_jxl_gain_map_box(data, size, parsed.box)) return false;
    size_t bytes_read = 0;
    if (!JxlGainMapReadBundle(&parsed.bundle, parsed.box.data(), parsed.box.size(), &bytes_read) ||
        bytes_read > parsed.box.size()) {
        return false;
    }
    if (!parsed.bundle.gain_map || parsed.bundle.gain_map_size < 2 ||
        !parsed.bundle.gain_map_metadata || parsed.bundle.gain_map_metadata_size == 0) {
        return false;
    }
    std::vector<uint8_t> meta_bytes(parsed.bundle.gain_map_metadata,
                                    parsed.bundle.gain_map_metadata + parsed.bundle.gain_map_metadata_size);
    if (ultrahdr::uhdr_gainmap_metadata_frac::decodeGainmapMetadata(meta_bytes, &parsed.meta).error_code != UHDR_CODEC_OK) {
        return false;
    }
    const auto& m = parsed.meta;
    if (m.baseHdrHeadroomD == 0 || m.alternateHdrHeadroomD == 0) return false;
    for (unsigned c = 0; c < 3; ++c) {
        if (m.gainMapMinD[c] == 0 || m.gainMapMaxD[c] == 0 || m.gainMapGammaD[c] == 0 ||
            m.gainMapGammaN[c] == 0 || m.baseOffsetD[c] == 0 || m.alternateOffsetD[c] == 0) {
            return false;
        }
    }
    return true;
}

void populate_avif_gain_map_metadata(const ParsedJxlGainMap& parsed, avifGainMap* gm, int base_primaries) {
    const auto& m = parsed.meta;
    gm->useBaseColorSpace = m.useBaseColorSpace ? AVIF_TRUE : AVIF_FALSE;
    gm->baseHdrHeadroom = {m.baseHdrHeadroomN, m.baseHdrHeadroomD};
    gm->alternateHdrHeadroom = {m.alternateHdrHeadroomN, m.alternateHdrHeadroomD};
    for (unsigned c = 0; c < 3; ++c) {
        gm->gainMapMin[c] = {m.gainMapMinN[c], m.gainMapMinD[c]};
        gm->gainMapMax[c] = {m.gainMapMaxN[c], m.gainMapMaxD[c]};
        gm->gainMapGamma[c] = {m.gainMapGammaN[c], m.gainMapGammaD[c]};
        gm->baseOffset[c] = {m.baseOffsetN[c], m.baseOffsetD[c]};
        gm->alternateOffset[c] = {m.alternateOffsetN[c], m.alternateOffsetD[c]};
    }
    gm->altColorPrimaries = static_cast<avifColorPrimaries>(base_primaries);
    gm->altTransferCharacteristics = AVIF_TRANSFER_CHARACTERISTICS_PQ;
    if (parsed.bundle.has_color_encoding) {
        const auto& ce = parsed.bundle.color_encoding;
        if (ce.primaries == JXL_PRIMARIES_2100) gm->altColorPrimaries = AVIF_COLOR_PRIMARIES_BT2020;
        else if (ce.primaries == JXL_PRIMARIES_P3) {
            gm->altColorPrimaries = ce.white_point == JXL_WHITE_POINT_DCI
                ? AVIF_COLOR_PRIMARIES_SMPTE431 : AVIF_COLOR_PRIMARIES_SMPTE432;
        } else if (ce.primaries == JXL_PRIMARIES_SRGB) {
            gm->altColorPrimaries = AVIF_COLOR_PRIMARIES_BT709;
        }
        if (ce.transfer_function == JXL_TRANSFER_FUNCTION_PQ) {
            gm->altTransferCharacteristics = AVIF_TRANSFER_CHARACTERISTICS_PQ;
        } else if (ce.transfer_function == JXL_TRANSFER_FUNCTION_HLG) {
            gm->altTransferCharacteristics = AVIF_TRANSFER_CHARACTERISTICS_HLG;
        } else if (ce.transfer_function == JXL_TRANSFER_FUNCTION_LINEAR) {
            gm->altTransferCharacteristics = AVIF_TRANSFER_CHARACTERISTICS_LINEAR;
        } else if (ce.transfer_function == JXL_TRANSFER_FUNCTION_SRGB) {
            gm->altTransferCharacteristics = AVIF_TRANSFER_CHARACTERISTICS_SRGB;
        }
    }
    gm->altMatrixCoefficients = AVIF_MATRIX_COEFFICIENTS_BT709;
    gm->altYUVRange = AVIF_RANGE_FULL;
    gm->altDepth = 10;
    gm->altPlaneCount = 3;
}

bool decode_jxl_gain_map_codestream(const uint8_t* cs, size_t cs_size, std::vector<float>& codes,
                                    unsigned& gw, unsigned& gh, unsigned& bits, bool& gray) {
    codes.clear();
    gw = gh = bits = 0;
    gray = false;
    if (!cs || cs_size < 2) return false;
    auto dec = JxlDecoderMake(nullptr);
    if (!dec || JxlDecoderSubscribeEvents(dec.get(), JXL_DEC_BASIC_INFO | JXL_DEC_FULL_IMAGE) != JXL_DEC_SUCCESS) {
        return false;
    }
    JxlDecoderSetInput(dec.get(), cs, cs_size);
    JxlDecoderCloseInput(dec.get());
    JxlBasicInfo info{};
    JxlPixelFormat fmt{};
    std::vector<float> buf;
    for (;;) {
        const auto status = JxlDecoderProcessInput(dec.get());
        if (status == JXL_DEC_BASIC_INFO) {
            if (JxlDecoderGetBasicInfo(dec.get(), &info) != JXL_DEC_SUCCESS ||
                info.xsize == 0 || info.ysize == 0 || !fits_working_image(info.xsize, info.ysize) ||
                info.have_animation || (info.num_color_channels != 1 && info.num_color_channels != 3)) {
                return false;
            }
            gw = info.xsize;
            gh = info.ysize;
            bits = info.bits_per_sample;
            gray = info.num_color_channels == 1;
            fmt = {info.num_color_channels, JXL_TYPE_FLOAT, JXL_NATIVE_ENDIAN, 0};
            buf.resize(size_t(gw) * gh * info.num_color_channels);
        } else if (status == JXL_DEC_NEED_IMAGE_OUT_BUFFER) {
            if (JxlDecoderSetImageOutBuffer(dec.get(), &fmt, buf.data(), buf.size() * sizeof(float)) != JXL_DEC_SUCCESS) {
                return false;
            }
        } else if (status == JXL_DEC_FULL_IMAGE) {
            for (float& v : buf) v = std::isfinite(v) ? std::clamp(v, 0.f, 1.f) : 0.f;
            if (gray) {
                codes.resize(size_t(gw) * gh * 3);
                for (size_t i = 0; i < size_t(gw) * gh; ++i) {
                    codes[i * 3] = codes[i * 3 + 1] = codes[i * 3 + 2] = buf[i];
                }
            } else {
                codes = std::move(buf);
            }
            return true;
        } else if (status == JXL_DEC_ERROR || status == JXL_DEC_NEED_MORE_INPUT || status == JXL_DEC_SUCCESS) {
            return false;
        }
    }
}

// Scatter the final, linear scanline fragments into the same fractional
// footprints as scale_rgba_working. libjxl can deliver fragments out of order.
struct JxlAreaFilter {
    struct Sum {
        double rgb[3]{}, alpha = 0, area = 0;
    };
    unsigned w, h, nw, nh;
    float scale;
    std::vector<Sum> sums;
    std::mutex rows[64];

    JxlAreaFilter(unsigned width, unsigned height, unsigned target_w, unsigned target_h, float factor)
        : w(width), h(height), nw(target_w), nh(target_h), scale(factor), sums(size_t(nw) * nh) {}

    static void accept(void* context, size_t x, size_t y, size_t count, const void* buffer) {
        auto& f = *static_cast<JxlAreaFilter*>(context);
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

// Decode to straight-alpha linear RGBA (1.0 = 203-nit SDR white).
// max_edge_hint is opportunistic. The caller still scales any full-sized result.
template<class Sample>
int decode_jxl_impl(const uint8_t* data, size_t len, std::vector<Sample>& out_rgba,
                             unsigned& w, unsigned& h, uhdr_color_gamut_t* out_cg,
                             bool* out_force_hdr = nullptr, int* out_transfer_cicp = nullptr,
                             bool composite_alpha_on_black = true, unsigned thumbnail_edge = 0,
                             bool export_bt2020 = false, std::vector<uint8_t>* out_exif = nullptr, int* out_source_depth = nullptr,
                             const AnimationFrameReader* frames = nullptr,
                             const std::function<bool()>& cancelled = {},
                             std::vector<float>* out_sdr = nullptr,
                             bool ignore_gain_map = false, unsigned max_edge_hint = 0) {
    if (out_source_depth) *out_source_depth = 0;
    if (out_exif) out_exif->clear();
    if (out_sdr) out_sdr->clear();
    if (out_cg) *out_cg = UHDR_CG_BT_709;
    if (out_force_hdr) *out_force_hdr = false;
    if (out_transfer_cicp) *out_transfer_cicp = 0;
    if (!data || len == 0) return -1;

    ParsedJxlGainMap parsed_gain{};
    const bool has_gain = !frames && !ignore_gain_map && parse_jxl_gain_map(data, len, parsed_gain);

    std::unique_ptr<JxlAreaFilter> filter;
    auto runner = JxlResizableParallelRunnerMake(nullptr);
    auto dec = JxlDecoderMake(nullptr);
    if (!dec) return -2;

    const JxlCmsInterface* cms = JxlGetDefaultCms();
    if (!cms) {
        ALOGE("libjxl default CMS unavailable");
        return -3;
    }
    if (JxlDecoderSetCms(dec.get(), *cms) != JXL_DEC_SUCCESS) {
        ALOGE("libjxl default CMS setup failed");
        return -3;
    }
    (void)JxlDecoderSetUnpremultiplyAlpha(dec.get(), JXL_TRUE);

    const bool progressive_thumb = thumbnail_edge > 0 && !has_gain;
    const int events = JXL_DEC_BASIC_INFO | JXL_DEC_COLOR_ENCODING | JXL_DEC_FULL_IMAGE |
        (frames ? JXL_DEC_FRAME : 0) |
        (progressive_thumb ? JXL_DEC_FRAME_PROGRESSION : 0);
    if (JxlDecoderSubscribeEvents(dec.get(), events) !=
        JXL_DEC_SUCCESS) {
        return -4;
    }
    if (progressive_thumb &&
        JxlDecoderSetProgressiveDetail(dec.get(), kLastPasses) != JXL_DEC_SUCCESS) return -4;
    JxlDecoderSetParallelRunner(dec.get(), JxlResizableParallelRunner, runner.get());

    JxlDecoderSetInput(dec.get(), data, len);
    JxlDecoderCloseInput(dec.get());

    JxlBasicInfo info{};
    JxlFrameHeader frame_header{};
    JxlColorEncoding src_encoding{};
    bool have_src = false;
    bool is_pq = false;
    bool is_hlg = false;
    uhdr_color_gamut_t cg = UHDR_CG_BT_709;
    std::vector<uint8_t> source_icc;
    std::vector<float> pixels;
    std::vector<float> black;
    int black_index=-1;
    JxlPixelFormat format = {4, JXL_TYPE_FLOAT, JXL_NATIVE_ENDIAN, 0};
    bool declared_hdr = false;
    float scale = 1.f, cms_intensity = 0.f;
    bool to_bt2020 = false;
    const auto prepare_output = [&]() {
        const float intensity = info.intensity_target;
        const bool scrgb = info.exponent_bits_per_sample > 0 && have_src &&
            src_encoding.transfer_function == JXL_TRANSFER_FUNCTION_LINEAR &&
            src_encoding.primaries == JXL_PRIMARIES_SRGB && intensity == 80.f;
        const bool apply_gain = has_gain && !info.have_animation;
        to_bt2020 = !apply_gain && export_bt2020 && info.exponent_bits_per_sample > 0 &&
            cg == UHDR_CG_BT_709 && have_src && is_linear_working_encoding(src_encoding, cg);
        declared_hdr = apply_gain || is_pq || is_hlg || (std::isfinite(intensity) && intensity >= 400.f) || scrgb;
        cms_intensity = std::clamp(std::isfinite(intensity) && intensity > 0.f ? intensity : 1000.f,
                                   is_pq ? 1.f : kSdrWhiteNits, kMaxNits);
        if (!apply_gain && declared_hdr) {
            float peak = info.uses_original_profile && (is_pq || is_hlg) ? cms_intensity : intensity;
            if (!std::isfinite(peak) || peak < 1.f) peak = 1000.f;
            // PQ may peak below SDR white. Undo CMS normalization without raising it.
            if (is_pq) scale = peak / kSdrWhiteNits;
            else if (scrgb) scale = 80.f / kSdrWhiteNits;
            else if constexpr (std::is_same_v<Sample,float>) scale = std::max(peak / kSdrWhiteNits, 1.f);
            else scale = std::clamp(peak / kSdrWhiteNits, 1.f, kMaxLinear);
        }
        if (out_force_hdr) *out_force_hdr = declared_hdr;
        if (out_transfer_cicp) *out_transfer_cicp = is_pq ? 16 : is_hlg ? 18 : 0;
    };
    const auto decode_next=[&]() -> int {
        for (;;) {
            if(cancelled&&cancelled())throw std::runtime_error("Animation decode cancelled");
            const auto status = JxlDecoderProcessInput(dec.get());
            if (status == JXL_DEC_ERROR || status == JXL_DEC_NEED_MORE_INPUT)return -5;
            if (status == JXL_DEC_BASIC_INFO) {
                if (JxlDecoderGetBasicInfo(dec.get(), &info) != JXL_DEC_SUCCESS) return -7;
                for(unsigned i=0;i<info.num_extra_channels;++i) {
                    JxlExtraChannelInfo extra;
                    if(JxlDecoderGetExtraChannelInfo(dec.get(),i,&extra)!=JXL_DEC_SUCCESS)return -7;
                    if(extra.type==JXL_CHANNEL_BLACK)black_index=static_cast<int>(i);
                }
                if(black_index>=0&&info.alpha_bits)return -7;
                if (out_source_depth) *out_source_depth = static_cast<int>(info.bits_per_sample);
                w = info.xsize;
                h = info.ysize;
                if (w == 0 || h == 0 || !fits_working_image(w,h)) return -8;
                JxlResizableParallelRunnerSetThreads(
                    runner.get(), std::min<size_t>(JxlResizableParallelRunnerSuggestThreads(w, h), hdr_pixel_jobs(static_cast<size_t>(w) * h)));
            } else if (status == JXL_DEC_FRAME) {
                if (JxlDecoderGetFrameHeader(dec.get(), &frame_header) != JXL_DEC_SUCCESS) return -7;
            } else if (status == JXL_DEC_COLOR_ENCODING) {
                have_src = JxlDecoderGetColorAsEncodedProfile(
                               dec.get(), JXL_COLOR_PROFILE_TARGET_ORIGINAL, &src_encoding) ==
                    JXL_DEC_SUCCESS;
                if (have_src) {
                    is_pq = src_encoding.transfer_function == JXL_TRANSFER_FUNCTION_PQ;
                    is_hlg = src_encoding.transfer_function == JXL_TRANSFER_FUNCTION_HLG;
                }
                JxlColorEncoding linear_output{};
                choose_linear_output(have_src ? &src_encoding : nullptr, have_src, is_pq, is_hlg,
                                     &linear_output, &cg);

                // TARGET_DATA incorrectly remains the original profile for modular images in
                // libjxl 0.11.1, so retain TARGET_ORIGINAL for the explicit transform below.
                if (info.uses_original_profile && !(have_src && is_linear_working_encoding(src_encoding, cg))) {
                    size_t icc_size = 0;
                    if (JxlDecoderGetICCProfileSize(dec.get(), JXL_COLOR_PROFILE_TARGET_ORIGINAL,
                                                    &icc_size) == JXL_DEC_SUCCESS &&
                        icc_size > 0 && icc_size <= 16u * 1024u * 1024u) {
                        source_icc.resize(icc_size);
                        if (JxlDecoderGetColorAsICCProfile(
                                dec.get(), JXL_COLOR_PROFILE_TARGET_ORIGINAL, source_icc.data(),
                                source_icc.size()) != JXL_DEC_SUCCESS) {
                            source_icc.clear();
                        } else if(!have_src && info.exponent_bits_per_sample==0) {
                            skcms_ICCProfile profile{};
                            if(skcms_Parse(source_icc.data(),source_icc.size(),&profile))
                                cg=sdr_profile_gamut(profile);
                        }
                    }
                }
                if (!info.uses_original_profile) {
                    if (JxlDecoderSetOutputColorProfile(dec.get(), &linear_output, nullptr, 0) !=
                        JXL_DEC_SUCCESS) {
                        ALOGE("libjxl cannot convert source profile to linear output");
                        return -9;
                    }
                }
                if (out_cg) *out_cg = cg;
            } else if (status == JXL_DEC_NEED_IMAGE_OUT_BUFFER) {
                prepare_output();
                const unsigned edge = std::max(w, h);
                const bool linear = !info.uses_original_profile || (have_src && is_linear_working_encoding(src_encoding, cg));
                if (max_edge_hint && max_edge_hint < edge && linear && !to_bt2020 &&
                    !has_gain && black_index < 0 && !info.have_animation && !frames) {
                    const unsigned nw = std::max(1u, unsigned(uint64_t(w) * max_edge_hint / edge));
                    const unsigned nh = std::max(1u, unsigned(uint64_t(h) * max_edge_hint / edge));
                    // Near native size, the double accumulators cost more than an RGBA frame.
                    if (size_t(nw) * nh <= size_t(w) * h * 16 / sizeof(JxlAreaFilter::Sum)) {
                        filter = std::make_unique<JxlAreaFilter>(w, h, nw, nh, scale);
                        if (JxlDecoderSetImageOutCallback(dec.get(), &format, JxlAreaFilter::accept, filter.get()) != JXL_DEC_SUCCESS)
                            return -11;
                        continue;
                    }
                }
                size_t buffer_size = 0;
                if (JxlDecoderImageOutBufferSize(dec.get(), &format, &buffer_size) != JXL_DEC_SUCCESS) {
                    return -10;
                }
                pixels.resize(buffer_size / sizeof(float));
                if (JxlDecoderSetImageOutBuffer(dec.get(), &format, pixels.data(), buffer_size) !=
                    JXL_DEC_SUCCESS) {
                    return -11;
                }
                if(black_index>=0) {
                    size_t count=0;
                    if(JxlDecoderExtraChannelBufferSize(dec.get(),&format,&count,black_index)!=JXL_DEC_SUCCESS)return -11;
                    black.resize(count/sizeof(float));
                    if(JxlDecoderSetExtraChannelBuffer(dec.get(),&format,black.data(),count,black_index)!=JXL_DEC_SUCCESS)return -11;
                }
            } else if (status == JXL_DEC_FRAME_PROGRESSION && thumbnail_edge > 0) {
                const size_t ratio = JxlDecoderGetIntendedDownsamplingRatio(dec.get());
                // Finish the first progressive rendition with enough source detail.
                // Files without suitable steps simply continue to the complete frame.
                if (ratio > 0 && (std::max(w, h) + ratio - 1) / ratio >= thumbnail_edge &&
                    JxlDecoderFlushImage(dec.get()) == JXL_DEC_SUCCESS) return JXL_DEC_FULL_IMAGE;
            } else if (status == JXL_DEC_FULL_IMAGE || status == JXL_DEC_SUCCESS)return int(status);
        }
    };

    const auto render_frame=[&](unsigned orientation) -> int {
        w=info.xsize;
        h=info.ysize;

        if (pixels.empty() || w == 0 || h == 0) return -12;

        const size_t pixels_n = static_cast<size_t>(w) * static_cast<size_t>(h);
        if(source_icc.size()>=20&&!std::memcmp(source_icc.data()+16,"CMYK",4)) {
            if(black.size()!=pixels_n)return -13;
            for(size_t i=0;i<pixels_n;++i)pixels[i*4+3]=black[i];
        }
        const bool original_profile = info.uses_original_profile == JXL_TRUE;
        const bool hdr_cms = original_profile && (is_pq || is_hlg);
        if (hdr_cms) {
            const size_t channels = have_src && src_encoding.color_space == JXL_COLOR_SPACE_GRAY ? 1 : 3;
            if (!transform_original_hdr_to_linear(pixels, pixels_n, source_icc, cg, channels, cms_intensity)) return -13;
        } else if (original_profile && !(have_src && is_linear_working_encoding(src_encoding, cg)) &&
                   !transform_original_profile_to_linear(pixels, pixels_n, source_icc, cg)) {
            return -13;
        }

        // Floating-point linear sRGB can carry WCG through signed RGB, just like
        // scRGB JXR. Convert before converted_sample clips negative channels. JXL's
        // own intensity_target remains authoritative; do not apply JXR's 80-nit scale.
        const bool apply_gain = has_gain && !info.have_animation;
        uhdr_color_gamut_t output_gamut = to_bt2020 ? UHDR_CG_BT_2100 : cg;
        if(out_cg)*out_cg=output_gamut;

        const float intensity = info.intensity_target;
        std::vector<float> sdr_linear;
        if (apply_gain) {
            std::vector<float> gain_codes;
            unsigned gw = 0, gh = 0, gbits = 0;
            bool ggray = false;
            if (!decode_jxl_gain_map_codestream(parsed_gain.bundle.gain_map, parsed_gain.bundle.gain_map_size,
                                                gain_codes, gw, gh, gbits, ggray)) {
                return -14;
            }
            const int base_cp = cg == UHDR_CG_BT_2100 ? 9 : cg == UHDR_CG_DISPLAY_P3 ? 12 : 1;
            avifGainMap gm{};
            populate_avif_gain_map_metadata(parsed_gain, &gm, base_cp);
            std::vector<float> hdr_linear;
            std::vector<float>* sdr_ptr = nullptr;
            if constexpr (std::is_same_v<Sample, float>) {
                if (out_sdr) sdr_ptr = &sdr_linear;
            }
            if (!reconstruct_gain_map_linear_f32(pixels, w, h, cg, &gm, gain_codes, gw, gh,
                                                 hdr_linear, output_gamut, sdr_ptr)) {
                return -14;
            }
            pixels = std::move(hdr_linear);
            cg = output_gamut;
            if (out_cg) *out_cg = output_gamut;
        }

        const auto converted_sample = [&](size_t i, float* sample) {
            float r = pixels[i * 4 + 0];
            float g = pixels[i * 4 + 1];
            float b = pixels[i * 4 + 2];
            float a = pixels[i * 4 + 3];

            float rl = r * scale;
            float gl = g * scale;
            float bl = b * scale;
            if (to_bt2020) {
                if (!std::isfinite(rl)) rl = 0.f;
                if (!std::isfinite(gl)) gl = 0.f;
                if (!std::isfinite(bl)) bl = 0.f;
                linear_bt709_to_bt2020(rl, gl, bl);
            }
            if (!std::isfinite(a) || a < 0.f) a = 0.f;
            if (a > 1.f) a = 1.f;
            if (composite_alpha_on_black && a < 1.f) {
                rl *= a;
                gl *= a;
                bl *= a;
                a = 1.f;
            }

            rl = sanitize_working<Sample>(rl);
            gl = sanitize_working<Sample>(gl);
            bl = sanitize_working<Sample>(bl);
            sample[0] = rl;
            sample[1] = gl;
            sample[2] = bl;
            sample[3] = a;
        };
        if (thumbnail_edge > 0 && std::max(w, h) > thumbnail_edge) {
            // Box-filter CMS-converted linear floats straight into the thumbnail.
            // Avoid a full-resolution F16 allocation, conversion and second read.
            // Alpha/compositing runs before averaging, as in the full-frame path.
            const unsigned edge = std::max(w, h);
            const unsigned nw = std::max(1u, static_cast<unsigned>(static_cast<uint64_t>(w) * thumbnail_edge / edge));
            const unsigned nh = std::max(1u, static_cast<unsigned>(static_cast<uint64_t>(h) * thumbnail_edge / edge));
            out_rgba.resize(static_cast<size_t>(nw) * nh * 4);
            hdr_parallel_pixels(nh, hdr_pixel_jobs(pixels_n), [&](size_t begin, size_t end, unsigned) {
                for (size_t y = begin; y < end; ++y) {
                    const unsigned sy0 = y * h / nh, sy1 = (y + 1) * h / nh;
                    for (unsigned x = 0; x < nw; ++x) {
                        const unsigned sx0 = x * w / nw, sx1 = (x + 1) * w / nw;
                        float sum[4]{};
                        for (unsigned sy = sy0; sy < sy1; ++sy) {
                            for (unsigned sx = sx0; sx < sx1; ++sx) {
                                float sample[4];
                                converted_sample(static_cast<size_t>(sy) * w + sx, sample);
                                for(unsigned c=0;c<3;++c)sum[c]+=sample[c]*sample[3];
                                sum[3]+=sample[3];
                            }
                        }
                        const float count = static_cast<float>((sy1 - sy0) * (sx1 - sx0));
                        const size_t offset = (static_cast<size_t>(y) * nw + x) * 4;
                        for(unsigned c=0;c<3;++c)out_rgba[offset+c]=store_working<Sample>(sum[3]>0.f?sum[c]/sum[3]:0.f);
                        out_rgba[offset+3]=store_working<Sample>(sum[3]/count);
                    }
                }
            });
            w = nw;
            h = nh;
        } else if constexpr (std::is_same_v<Sample, float>) {
            // Each conversion reads only its own RGBA tuple before writing it.
            hdr_parallel_pixels(pixels_n, hdr_pixel_jobs(pixels_n), [&](size_t begin, size_t end, unsigned) {
                for (size_t i = begin; i < end; ++i) converted_sample(i, pixels.data() + i * 4);
            });
            out_rgba = std::move(pixels);
        } else {
            out_rgba.resize(pixels_n * 4);
            hdr_parallel_pixels(pixels_n, hdr_pixel_jobs(pixels_n), [&](size_t begin, size_t end, unsigned) {
                for (size_t i = begin; i < end; ++i) {
                    float sample[4];
                    converted_sample(i, sample);
                    for (unsigned c = 0; c < 4; ++c) out_rgba[i * 4 + c] = store_working<Sample>(sample[c]);
                }
            });
        }

        const unsigned orig_w = w, orig_h = h;
        orient_image(out_rgba,w,h,orientation);
        if constexpr (std::is_same_v<Sample, float>) {
            if (out_sdr && !sdr_linear.empty()) {
                unsigned sw = orig_w, sh = orig_h;
                orient_image(sdr_linear, sw, sh, orientation);
                *out_sdr = std::move(sdr_linear);
            }
        }

        ALOGI("JXL CMS %ux%u cg=%d pq=%d hlg=%d original=%d intensity=%.1f scale=%.3f hdr=%d "
              "composite=%d",
              w, h, (int)output_gamut, is_pq ? 1 : 0, is_hlg ? 1 : 0, original_profile ? 1 : 0, intensity, scale,
              declared_hdr ? 1 : 0, composite_alpha_on_black ? 1 : 0);
        return 0;
    };

    int status=decode_next();
    if(status!=JXL_DEC_FULL_IMAGE)return status<0?status:-12;
    if (!frames) {
        dec.reset();
        runner.reset();
    }
    const unsigned orientation=jxl_exif_orientation(data,len,out_exif);
    if constexpr (std::is_same_v<Sample, float>) {
        if (filter) {
            w = filter->nw;
            h = filter->nh;
            filter->finish(out_rgba);
            filter.reset();
            orient_image(out_rgba, w, h, orientation);
            return 0;
        }
    }
    do {
        if(const int rc=render_frame(orientation);rc!=0)return rc;
        if(!frames)return 0;
        if constexpr(std::is_same_v<Sample,float>) {
            RegularImage image;
            image.format="JXL";image.width=w;image.height=h;image.bits=info.bits_per_sample;
            image.floating_pixels=std::move(out_rgba);
            if(out_exif)image.exif=*out_exif;
            const auto& timing=info.animation;
            const double duration=timing.tps_numerator?
                double(frame_header.duration)*timing.tps_denominator/timing.tps_numerator:0.;
            (*frames)({std::move(image),out_cg?*out_cg:UHDR_CG_BT_709,duration,timing.num_loops});
        }
        status=decode_next();
    } while(status==JXL_DEC_FULL_IMAGE);
    return status==JXL_DEC_SUCCESS?0:status;
}

}  // namespace


int decode_jxl_animation(const uint8_t* data,size_t size,bool bt2020,const AnimationFrameReader& frames,
                         const std::function<bool()>& cancelled) {
    std::vector<float> rgba;
    std::vector<uint8_t> exif;
    unsigned w=0,h=0;
    uhdr_color_gamut_t gamut;
    return decode_jxl_impl(data,size,rgba,w,h,&gamut,nullptr,nullptr,false,0,bt2020,&exif,nullptr,&frames,cancelled);
}

int decode_jxl_to_linear_f16(const uint8_t* data,size_t size,std::vector<uint16_t>& rgba,unsigned& w,unsigned& h,
    uhdr_color_gamut_t* gamut,bool* hdr,int* transfer,bool composite,unsigned edge,bool bt2020,std::vector<uint8_t>* exif,int* depth) {
    return decode_jxl_impl(data,size,rgba,w,h,gamut,hdr,transfer,composite,edge,bt2020,exif,depth);
}

int decode_jxl_to_linear_f32(const uint8_t* data,size_t size,std::vector<float>& rgba,unsigned& w,unsigned& h,
    uhdr_color_gamut_t* gamut,bool* hdr,int* transfer,bool bt2020,std::vector<uint8_t>* exif,std::vector<float>* sdr,unsigned max_edge_hint) {
    return decode_jxl_impl(data,size,rgba,w,h,gamut,hdr,transfer,false,0,bt2020,exif,nullptr,nullptr,{},sdr,false,max_edge_hint);
}

bool has_jxl_gain_map(const uint8_t* data,size_t size) {
    ParsedJxlGainMap parsed{};
    return parse_jxl_gain_map(data,size,parsed);
}

int decode_jxl_base_to_linear_f32(const uint8_t* data,size_t size,std::vector<float>& rgba,unsigned& w,unsigned& h,
                                  uhdr_color_gamut_t* gamut,std::vector<uint8_t>* exif) {
    return decode_jxl_impl(data,size,rgba,w,h,gamut,nullptr,nullptr,false,0,false,exif,nullptr,nullptr,{},nullptr,true);
}

bool decode_jxl_gain_map_for_export(const uint8_t* data,size_t size,avifGainMap* dst,
                                    std::vector<float>& codes,unsigned& gw,unsigned& gh,
                                    unsigned& bits,bool& gray,int base_primaries) {
    if(!dst)return false;
    ParsedJxlGainMap parsed{};
    if(!parse_jxl_gain_map(data,size,parsed))return false;
    if(!decode_jxl_gain_map_codestream(parsed.bundle.gain_map,parsed.bundle.gain_map_size,codes,gw,gh,bits,gray))
        return false;
    populate_avif_gain_map_metadata(parsed,dst,base_primaries);
    return true;
}

// libjxl applies the codestream orientation itself. Some metadata editors
// instead write an EXIF-only orientation, including in Brotli-compressed boxes.
unsigned jxl_exif_orientation(const uint8_t* data,size_t size,std::vector<uint8_t>* exif) {
    if(exif)exif->clear();
    if(size<12 || std::memcmp(data,"\0\0\0\x0cJXL \r\n\x87\n",12))return 1;
    auto dec=JxlDecoderMake(nullptr);
    if(!dec || JxlDecoderSetKeepOrientation(dec.get(),JXL_TRUE)!=JXL_DEC_SUCCESS ||
       JxlDecoderSetDecompressBoxes(dec.get(),JXL_TRUE)!=JXL_DEC_SUCCESS ||
       JxlDecoderSubscribeEvents(dec.get(),JXL_DEC_BASIC_INFO|JXL_DEC_BOX|JXL_DEC_BOX_COMPLETE)!=JXL_DEC_SUCCESS)return 1;
    JxlDecoderSetInput(dec.get(),data,size);JxlDecoderCloseInput(dec.get());
    bool nativeOrientation=false,collecting=false;
    std::vector<uint8_t> box,metadata;
    for(;;) {
        const auto status=JxlDecoderProcessInput(dec.get());
        if(status==JXL_DEC_BASIC_INFO) {
            JxlBasicInfo info{};
            if(JxlDecoderGetBasicInfo(dec.get(),&info)!=JXL_DEC_SUCCESS)return 1;
            nativeOrientation=info.orientation!=JXL_ORIENT_IDENTITY;
            if((nativeOrientation&&!exif)||!metadata.empty())break;
        } else if(status==JXL_DEC_BOX && metadata.empty()) {
            JxlBoxType type;
            if(JxlDecoderGetBoxType(dec.get(),type,JXL_TRUE)==JXL_DEC_SUCCESS && !std::memcmp(type,"Exif",4)) {
                box.resize(1024*1024);
                collecting=JxlDecoderSetBoxBuffer(dec.get(),box.data(),box.size())==JXL_DEC_SUCCESS;
            }
        } else if(status==JXL_DEC_BOX_COMPLETE && collecting) {
            box.resize(box.size()-JxlDecoderReleaseBoxBuffer(dec.get()));collecting=false;
            if(box.size()<4)continue;
            const size_t offset=uint32_t(box[0])<<24|uint32_t(box[1])<<16|uint32_t(box[2])<<8|box[3];
            if(offset<=box.size()-4)metadata.assign(box.begin()+4+offset,box.end());
            JxlBasicInfo info{};
            if(!metadata.empty()&&JxlDecoderGetBasicInfo(dec.get(),&info)==JXL_DEC_SUCCESS) {
                nativeOrientation=info.orientation!=JXL_ORIENT_IDENTITY;
                break;
            }
        } else if(status==JXL_DEC_BOX_NEED_MORE_OUTPUT && collecting) {
            JxlDecoderReleaseBoxBuffer(dec.get());collecting=false;
        } else if(status==JXL_DEC_SUCCESS||status==JXL_DEC_ERROR||status==JXL_DEC_NEED_MORE_INPUT)break;
    }
    const unsigned orientation=nativeOrientation?1:regular_orientation(metadata);
    if(exif)*exif=std::move(metadata);
    return orientation;
}

bool is_scrgb_jxl(const uint8_t* data,size_t size) {
    auto dec=JxlDecoderMake(nullptr);JxlBasicInfo info{};
    if(!dec || JxlDecoderSubscribeEvents(dec.get(),JXL_DEC_BASIC_INFO|JXL_DEC_COLOR_ENCODING)!=JXL_DEC_SUCCESS)return false;
    JxlDecoderSetInput(dec.get(),data,size);JxlDecoderCloseInput(dec.get());
    for(;;) {
        const auto status=JxlDecoderProcessInput(dec.get());
        if(status==JXL_DEC_BASIC_INFO) {
            if(JxlDecoderGetBasicInfo(dec.get(),&info)!=JXL_DEC_SUCCESS || info.intensity_target!=80.f || !info.exponent_bits_per_sample)return false;
        } else if(status==JXL_DEC_COLOR_ENCODING) {
            JxlColorEncoding color{};
            return JxlDecoderGetColorAsEncodedProfile(dec.get(),JXL_COLOR_PROFILE_TARGET_ORIGINAL,&color)==JXL_DEC_SUCCESS &&
                color.color_space==JXL_COLOR_SPACE_RGB && color.white_point==JXL_WHITE_POINT_D65 &&
                color.primaries==JXL_PRIMARIES_SRGB && color.transfer_function==JXL_TRANSFER_FUNCTION_LINEAR;
        } else if(status==JXL_DEC_ERROR || status==JXL_DEC_NEED_MORE_INPUT || status==JXL_DEC_SUCCESS)return false;
    }
}

// Header-only probe for direct integer SDR exports; never decode image pixels.
bool is_integer_jxl(const uint8_t* data,size_t size) {
    auto dec=JxlDecoderMake(nullptr);JxlBasicInfo info{};
    if(!dec || JxlDecoderSubscribeEvents(dec.get(),JXL_DEC_BASIC_INFO)!=JXL_DEC_SUCCESS)return false;
    JxlDecoderSetInput(dec.get(),data,size);JxlDecoderCloseInput(dec.get());
    for(;;) {
        const auto status=JxlDecoderProcessInput(dec.get());
        if(status==JXL_DEC_BASIC_INFO)return JxlDecoderGetBasicInfo(dec.get(),&info)==JXL_DEC_SUCCESS &&
            !info.exponent_bits_per_sample && info.bits_per_sample<=16;
        if(status==JXL_DEC_ERROR || status==JXL_DEC_NEED_MORE_INPUT || status==JXL_DEC_SUCCESS)return false;
    }
}
