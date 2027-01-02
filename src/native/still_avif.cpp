#include "still_gamma.h"
#include "output_file.h"
#include "avif_chroma.h"
#include "image_size.h"
#include "image_orientation.h"
// Derived from LocalViewer; see NOTICE and COPYING. Android entry points removed.
#include "codec_api.h"
#include "render_analysis.h"
#include "hdr_parallel.h"
#include "ultrahdr/icc.h"


#include <avif/avif.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <memory>
#include <numeric>
#include <vector>

namespace {
using Image = std::unique_ptr<avifImage, decltype(&avifImageDestroy)>;
using Encoder = std::unique_ptr<avifEncoder, decltype(&avifEncoderDestroy)>;
struct EncodedBytes {
    avifRWData data = AVIF_DATA_EMPTY;
    ~EncodedBytes() { avifRWDataFree(&data); }
};

avifColorPrimaries primaries(uhdr_color_gamut_t gamut) {
    return gamut == UHDR_CG_BT_2100 ? AVIF_COLOR_PRIMARIES_BT2020 :
           gamut == UHDR_CG_DISPLAY_P3 ? AVIF_COLOR_PRIMARIES_SMPTE432 : AVIF_COLOR_PRIMARIES_BT709;
}

bool set_sdr_profile(avifImage* image, uhdr_color_gamut_t gamut,uhdr_color_transfer_t transfer=UHDR_CT_SRGB,jxrc::SdrVideoGamma gamma=jxrc::SdrVideoGamma::srgb) {
    // CICP alone cannot describe BT.2020 + sRGB to every platform decoder.
    // Describe the encoded pixels: processing uses the selected curve, while a
    // direct source export may retain a linear curve instead.
    auto profile = transfer==UHDR_CT_SRGB?still_gamma::profile(gamut,gamma):ultrahdr::IccHelper::writeIccProfile(transfer, gamut);
    if (!profile || profile->getLength() <= ultrahdr::kICCIdentifierSize) return false;
    // IccHelper returns a JPEG APP2 payload. AVIF needs the bare ICC profile.
    return avifImageSetProfileICC(image,
        static_cast<const uint8_t*>(profile->getData()) + ultrahdr::kICCIdentifierSize,
        profile->getLength() - ultrahdr::kICCIdentifierSize) == AVIF_RESULT_OK;
}

Image make_image(unsigned w, unsigned h, unsigned depth, uhdr_color_gamut_t gamut, bool pq, StillEncodeQuality quality) {
    Image image(avifImageCreate(w, h, depth, avif_pixel_format(quality.avif_chroma)), avifImageDestroy);
    if (image) {
        image->colorPrimaries = primaries(gamut);
        image->transferCharacteristics = pq ? AVIF_TRANSFER_CHARACTERISTICS_PQ : AVIF_TRANSFER_CHARACTERISTICS_SRGB;
        // Identity + full range preserves the quantized RGB codes in lossless mode.
        image->matrixCoefficients = quality.avif_lossless() ? AVIF_MATRIX_COEFFICIENTS_IDENTITY :
            gamut == UHDR_CG_BT_2100 ? AVIF_MATRIX_COEFFICIENTS_BT2020_NCL : AVIF_MATRIX_COEFFICIENTS_BT709;
        image->yuvRange = AVIF_RANGE_FULL;
        image->alphaPremultiplied = AVIF_FALSE;
    }
    return image;
}

bool prepare_color_metadata(avifImage* image,const avifRGBImage& rgb,RenderAnalysis* analysis) {
    const auto* cached=analysis?analysis->cached_light(image->transferCharacteristics,image->depth):nullptr;
    if(cached) {
        image->clli.maxCLL=static_cast<uint16_t>(std::ceil(cached->peak));
        image->clli.maxPALL=static_cast<uint16_t>(std::ceil(cached->average));
        return true;
    }
    ContentLightLevels light;
    if(!complete_avif_color_metadata(image,&rgb,false,&light))return false;
    if(analysis&&image->transferCharacteristics==18)analysis->record_hlg(image->depth,light);
    return true;
}

struct AvifGridPlan {
    uint32_t cols = 1, rows = 1;
    uint32_t tile_w = 0, tile_h = 0;
    uint32_t gm_tile_w = 0, gm_tile_h = 0;
};

bool align_grid_tile(uint32_t dim, uint32_t cells, avifPixelFormat fmt, bool vertical, uint32_t& out_tile) {
    if (cells == 1) {
        out_tile = dim;
        return true;
    }
    const bool need_even = vertical ? (fmt == AVIF_PIXEL_FORMAT_YUV420)
                                    : (fmt == AVIF_PIXEL_FORMAT_YUV420 || fmt == AVIF_PIXEL_FORMAT_YUV422);
    if (need_even && (dim % 2 != 0)) return false;
    const uint32_t balanced = (dim + cells - 1u) / cells;
    const uint32_t min_tile = std::max(balanced, 64u);
    const uint32_t t64 = ((min_tile + 63u) / 64u) * 64u;
    if (uint64_t(cells - 1u) * t64 < dim) {
        out_tile = t64;
        return true;
    }
    const uint32_t step = need_even ? 2u : 1u;
    const uint32_t aligned = ((min_tile + step - 1u) / step) * step;
    if (uint64_t(cells - 1u) * aligned < dim) {
        out_tile = aligned;
        return true;
    }
    return false;
}

AvifGridPlan plan_avif_grid(const avifImage* image) {
    constexpr uint32_t kGridThreshold = 4096;
    constexpr uint32_t kTargetTile = 2048;
    AvifGridPlan plan;
    if (image->width <= kGridThreshold && image->height <= kGridThreshold) return plan;
    const uint32_t cols = std::clamp((image->width + kTargetTile - 1u) / kTargetTile, 1u, 256u);
    const uint32_t rows = std::clamp((image->height + kTargetTile - 1u) / kTargetTile, 1u, 256u);
    if (cols == 1 && rows == 1) return plan;
    uint32_t tile_w = 0, tile_h = 0, gm_tile_w = 0, gm_tile_h = 0;
    if (!align_grid_tile(image->width, cols, image->yuvFormat, false, tile_w) ||
        !align_grid_tile(image->height, rows, image->yuvFormat, true, tile_h)) {
        return plan;
    }
    if (image->gainMap && image->gainMap->image) {
        const avifImage* gm = image->gainMap->image;
        if (!align_grid_tile(gm->width, cols, gm->yuvFormat, false, gm_tile_w) ||
            !align_grid_tile(gm->height, rows, gm->yuvFormat, true, gm_tile_h)) {
            return plan;
        }
    }
    plan.cols = cols;
    plan.rows = rows;
    plan.tile_w = tile_w;
    plan.tile_h = tile_h;
    plan.gm_tile_w = gm_tile_w;
    plan.gm_tile_h = gm_tile_h;
    return plan;
}

int write_avif(avifImage* image, const char* path, StillEncodeQuality quality) {
    if(quality.remove_alpha)avifImageFreePlanes(image,AVIF_PLANES_A);
    if (quality.exif_size && avifImageSetMetadataExif(image, quality.exif, quality.exif_size) != AVIF_RESULT_OK) return -78;
    Encoder encoder(avifEncoderCreate(), avifEncoderDestroy);
    if (!encoder) return -71;

    const AvifGridPlan grid = plan_avif_grid(image);
    const bool use_grid = grid.cols > 1 || grid.rows > 1;
    const size_t tile_pixels = use_grid ? static_cast<size_t>(grid.tile_w) * grid.tile_h
                                        : static_cast<size_t>(image->width) * image->height;

    encoder->codecChoice = AVIF_CODEC_CHOICE_AOM;
    encoder->quality = quality.avif();
    encoder->qualityAlpha = AVIF_QUALITY_LOSSLESS;
    encoder->qualityGainMap = quality.avif_gain_map_quality();
    encoder->speed = quality.avif_speed;
    encoder->maxThreads = static_cast<int>(hdr_pixel_jobs(tile_pixels));
    encoder->autoTiling = AVIF_TRUE;

    std::vector<avifImage> cells;
    std::vector<avifGainMap> cell_gms;
    std::vector<avifImage> cell_gm_imgs;
    std::vector<const avifImage*> cell_ptrs;
    if (use_grid) {
        const size_t cell_count = static_cast<size_t>(grid.cols) * grid.rows;
        const bool has_gain_map = image->gainMap && image->gainMap->image;
        cells.assign(cell_count, avifImage{});
        if (has_gain_map) {
            cell_gms.assign(cell_count, avifGainMap{});
            cell_gm_imgs.assign(cell_count, avifImage{});
        }
        cell_ptrs.resize(cell_count);
        for (uint32_t r = 0; r < grid.rows; ++r) {
            for (uint32_t c = 0; c < grid.cols; ++c) {
                const size_t idx = static_cast<size_t>(r) * grid.cols + c;
                const uint32_t x = c * grid.tile_w;
                const uint32_t y = r * grid.tile_h;
                const avifCropRect rect{
                    x, y,
                    std::min(grid.tile_w, image->width - x),
                    std::min(grid.tile_h, image->height - y)
                };
                if (avifImageSetViewRect(&cells[idx], image, &rect) != AVIF_RESULT_OK) return -72;
                if (has_gain_map) {
                    const avifImage* gm = image->gainMap->image;
                    const uint32_t gx = c * grid.gm_tile_w;
                    const uint32_t gy = r * grid.gm_tile_h;
                    const avifCropRect gm_rect{
                        gx, gy,
                        std::min(grid.gm_tile_w, gm->width - gx),
                        std::min(grid.gm_tile_h, gm->height - gy)
                    };
                    if (avifImageSetViewRect(&cell_gm_imgs[idx], gm, &gm_rect) != AVIF_RESULT_OK) return -72;
                    cell_gms[idx] = *image->gainMap;
                    cell_gms[idx].image = &cell_gm_imgs[idx];
                    cells[idx].gainMap = &cell_gms[idx];
                }
                cell_ptrs[idx] = &cells[idx];
            }
        }
        // avifImageSetViewRect does not borrow icc/exif/xmp; libavif reads them from cell 0.
        cells[0].icc = image->icc;
        cells[0].exif = image->exif;
        cells[0].xmp = image->xmp;
    }

    auto add_frame = [&](avifAddImageFlags flags) -> avifResult {
        return use_grid
            ? avifEncoderAddImageGrid(encoder.get(), grid.cols, grid.rows, cell_ptrs.data(), flags)
            : avifEncoderAddImage(encoder.get(), image, 1, flags);
    };

    EncodedBytes output;
    avifResult result = AVIF_RESULT_OK;
    if (quality.progressive && !image->gainMap) {
        const int target_quality = quality.avif();
        const int base_quality = std::max(1, std::min(60, target_quality - 25));
        encoder->extraLayerCount = 1;
        encoder->quality = base_quality;
        result = add_frame(AVIF_ADD_IMAGE_FLAG_NONE);
        if (result == AVIF_RESULT_OK) {
            encoder->quality = target_quality;
            result = add_frame(AVIF_ADD_IMAGE_FLAG_NONE);
        }
        if (result == AVIF_RESULT_OK) {
            result = avifEncoderFinish(encoder.get(), &output.data);
        }
    } else if (use_grid) {
        result = add_frame(AVIF_ADD_IMAGE_FLAG_SINGLE);
        if (result == AVIF_RESULT_OK) {
            result = avifEncoderFinish(encoder.get(), &output.data);
        }
    } else {
        result = avifEncoderWrite(encoder.get(), image, &output.data);
    }
    if (result != AVIF_RESULT_OK) {
        
        return -72;
    }
    return write_output_bytes(path, output.data.data, output.data.size) ? 0 : -74;
}

avifRGBImage rgb_view(const avifImage* image, uint8_t* pixels, unsigned depth, unsigned bytes_per_channel) {
    avifRGBImage rgb;
    avifRGBImageSetDefaults(&rgb, image);
    rgb.format = AVIF_RGB_FORMAT_RGBA;
    rgb.depth = depth;
    rgb.pixels = pixels;
    rgb.rowBytes = image->width * 4 * bytes_per_channel;
    rgb.alphaPremultiplied = AVIF_FALSE;
    return rgb;
}
} // namespace

// Keep ICC and CICP consistent, and provide HDR light levels in the native
// AVIF clli box. Gain-map SDR bases deliberately use CICP: libavif requires it
// to reconstruct the ISO alternate rendition. Never invent mastering-display
// (mdcv) metadata: the source's mastering display is not known here.
bool complete_avif_color_metadata(avifImage* image,const avifRGBImage* rgb,bool preserve_hdr_metadata,ContentLightLevels* measured) {
    const auto cp=image->colorPrimaries,tc=image->transferCharacteristics;
    if(cp!=1&&cp!=9&&cp!=12)return true;
    const auto gamut=cp==9?UHDR_CG_BT_2100:cp==12?UHDR_CG_DISPLAY_P3:UHDR_CG_BT_709;
    if(tc!=16&&tc!=18) {
        if(!image->icc.size&&!image->gainMap&&image->yuvFormat!=AVIF_PIXEL_FORMAT_YUV400&&(tc==13||tc==8))
            return set_sdr_profile(image,gamut,tc==8?UHDR_CT_LINEAR:UHDR_CT_SRGB);
        return true;
    }
    avifRWDataFree(&image->icc);
    if(preserve_hdr_metadata&&(image->clli.maxCLL||image->clli.maxPALL))return true;
    std::vector<uint8_t> decoded;
    avifRGBImage source;
    if(!rgb) {
        decoded.resize(size_t(image->width)*image->height*8);
        source=rgb_view(image,decoded.data(),16,2);
        if(avifImageYUVToRGB(image,&source)!=AVIF_RESULT_OK)return false;
        rgb=&source;
    }
    std::vector<uint16_t> row(size_t(image->width)*4);
    std::vector<float> linear;
    const unsigned maximum=(1u<<rgb->depth)-1;
    double peak=0.,sum=0.;
    for(unsigned y=0;y<image->height;++y) {
        const auto* input=rgb->pixels+size_t(y)*rgb->rowBytes;
        for(size_t i=0;i<row.size();++i) {
            uint16_t code=input[i];if(rgb->depth>8)std::memcpy(&code,input+i*2,2);
            row[i]=static_cast<uint16_t>((uint32_t(code)*65535u+maximum/2)/maximum);
        }
        uhdr_color_gamut_t decoded_gamut;
        cicp_rgb_to_linear(reinterpret_cast<const uint8_t*>(row.data()),image->width,16,cp,tc,linear,decoded_gamut);
        for(unsigned x=0;x<image->width;++x) {
            const auto* p=linear.data()+size_t(x)*4;
            const double nits=std::clamp(double(std::max({p[0],p[1],p[2]}))*kSdrWhiteNits,0.,tc==16?10000.:1000.);
            peak=std::max(peak,nits);sum+=nits;
        }
    }
    // Integer-nit upper bounds (unlike PNG's 0.0001-nit fixed point).
    image->clli.maxCLL=static_cast<uint16_t>(std::ceil(peak));
    image->clli.maxPALL=static_cast<uint16_t>(std::ceil(sum/(double(image->width)*image->height)));
    if(measured)*measured={peak,sum/(double(image->width)*image->height)};
    return true;
}

int encode_avif_u8(unsigned w, unsigned h, const uint8_t* rgba, uhdr_color_gamut_t gamut,
                   const char* path, StillEncodeQuality quality) {
    if (!rgba || !path || !w || !h) return -70;
    auto image = make_image(w, h, 8, gamut, false, quality);
    if (!image) return -71;
    if (!set_sdr_profile(image.get(), gamut)) return -77;
    auto rgb = rgb_view(image.get(), const_cast<uint8_t*>(rgba), 8, 1);
    if (avifImageRGBToYUV(image.get(), &rgb) != AVIF_RESULT_OK) return -75;
    return write_avif(image.get(), path, quality);
}

int encode_avif_f16(unsigned w, unsigned h, uint16_t* rgba, uhdr_color_gamut_t gamut,
                    int mode, const char* path, StillEncodeQuality quality, const uint8_t* sdr_base) {
    if (!rgba || !path || !w || !h || mode < 0 || mode > 2) return -70;
    const size_t pixels = static_cast<size_t>(w) * h;
    const bool pq = mode == 1;
    const bool gain_map = mode == 2;
    const unsigned depth = quality.avif_depth();
    const unsigned maximum = (1u << depth) - 1;
    auto image = make_image(w, h, depth, gamut, pq, quality);
    if (!image) return -71;
    // PQ and ISO gain maps use their CICP/HDR metadata contracts. A base ICC
    // would also make libavif's ISO gain-map reconstruction unsupported.
    if (!pq && !gain_map && !set_sdr_profile(image.get(), gamut)) return -77;

    // Table transforms avoid per-pixel pow calls. Sanitize linear HDR for both
    // gain-map computation and luminance metadata; this buffer belongs to export.
    std::vector<uint16_t> codes(65536);
    std::vector<uint16_t> sanitized(65536);
    std::vector<uint16_t> hdr_codes(gain_map ? 65536 : 0);
    for (size_t i = 0; i < codes.size(); ++i) {
        float v = half_to_float(static_cast<uint16_t>(i));
        if (!std::isfinite(v)) v = 0.f;
        v = std::clamp(v, 0.f, kMaxLinear);
        sanitized[i] = float_to_half(v);
        const float hdr_code = pq || gain_map ? linear_to_pq_code(v) : 0.f;
        const float code = pq ? hdr_code : std::clamp(srgb_oetf(std::min(v, 1.f)), 0.f, 1.f);
        codes[i] = static_cast<uint16_t>(std::lround(code * maximum));
        if (gain_map) hdr_codes[i] = static_cast<uint16_t>(std::lround(hdr_code * 65535.f));
    }
    std::vector<uint16_t> encoded(depth>8?pixels*4:0);
    std::vector<uint8_t> encoded8(depth==8?pixels*4:0);
    const auto store=[&](size_t index,uint16_t value) {
        if(depth==8)encoded8[index]=static_cast<uint8_t>(value);
        else encoded[index]=value;
    };
    std::array<float, 8> peaks{};
    std::array<double, 8> averages{};
    const unsigned jobs = hdr_pixel_jobs(pixels);
    hdr_parallel_pixels(pixels, jobs, [&](size_t begin, size_t end, unsigned job) {
        float peak = 0.f;
        double sum = 0.0;
        for (size_t i = begin; i < end; ++i) {
            float luminance[3];
            for (unsigned c = 0; c < 3; ++c) {
                const auto code = rgba[i * 4 + c];
                store(i * 4 + c, gain_map && sdr_base ?
                    static_cast<uint16_t>((sdr_base[i * 4 + c] * maximum + 127u) / 255u) : codes[code]);
                rgba[i * 4 + c] = sanitized[code];
                luminance[c] = half_to_float(rgba[i * 4 + c]);
                peak = std::max(peak, luminance[c]);
            }
            // CTA-861 / AVIF clli uses the frame average of per-pixel maxRGB.
            sum += std::max({luminance[0],luminance[1],luminance[2]});
            float alpha = half_to_float(rgba[i * 4 + 3]);
            if (!std::isfinite(alpha)) alpha = 0.f;
            alpha = std::clamp(alpha, 0.f, 1.f);
            rgba[i * 4 + 3] = float_to_half(alpha);
            store(i * 4 + 3, static_cast<uint16_t>(std::lround(alpha * maximum)));
        }
        peaks[job] = peak;
        averages[job] = sum;
    });
    avifContentLightLevelInformationBox clli{};
    clli.maxCLL = static_cast<uint16_t>(std::lround(*std::max_element(peaks.begin(), peaks.end()) * kSdrWhiteNits));
    clli.maxPALL = static_cast<uint16_t>(std::lround(std::accumulate(averages.begin(), averages.end(), 0.0) / pixels * kSdrWhiteNits));
    if (pq) image->clli = clli;
    auto base_rgb = rgb_view(image.get(), depth==8?encoded8.data():reinterpret_cast<uint8_t*>(encoded.data()), depth, depth==8?1:2);
    if (avifImageRGBToYUV(image.get(), &base_rgb) != AVIF_RESULT_OK) return -75;

    if (gain_map) {
        image->gainMap = avifGainMapCreate();
        if (!image->gainMap) return -71;
        // Compute metadata from the full images; libavif then box-filters the
        // map to the requested size using its bundled scaling implementation.
        const unsigned scale = quality.avif_gain_map_scale();
        const unsigned map_depth = quality.avif_gain_map_depth();
        const avifPixelFormat map_fmt = quality.gain_map_rgb() ? AVIF_PIXEL_FORMAT_YUV444 : AVIF_PIXEL_FORMAT_YUV400;
        const bool map_lossless = quality.avif_gain_map_quality() == 100;
        image->gainMap->image = avifImageCreate((w + scale - 1) / scale, (h + scale - 1) / scale,
                                               map_depth, map_fmt);
        if (!image->gainMap->image) return -71;
        image->gainMap->image->matrixCoefficients = (map_lossless && map_fmt != AVIF_PIXEL_FORMAT_YUV400) ?
            AVIF_MATRIX_COEFFICIENTS_IDENTITY : AVIF_MATRIX_COEFFICIENTS_BT709;
        image->gainMap->image->yuvRange = AVIF_RANGE_FULL;
        // libavif clamps the LINEAR transfer to [0,1]. Pass 16-bit PQ instead,
        // so gain-map math retains HDR values above SDR white (203 nits).
        hdr_parallel_pixels(pixels, jobs, [&](size_t begin, size_t end, unsigned) {
            for (size_t i = begin; i < end; ++i) {
                for (unsigned c = 0; c < 3; ++c) rgba[i * 4 + c] = hdr_codes[rgba[i * 4 + c]];
                rgba[i * 4 + 3] = static_cast<uint16_t>(std::lround(half_to_float(rgba[i * 4 + 3]) * 65535.f));
            }
        });
        auto hdr_rgb = rgb_view(image.get(), reinterpret_cast<uint8_t*>(rgba), 16, 2);
        avifDiagnostics diagnostics{};
        if (avifRGBImageComputeGainMap(&base_rgb, image->colorPrimaries, AVIF_TRANSFER_CHARACTERISTICS_SRGB,
                                      &hdr_rgb, image->colorPrimaries, AVIF_TRANSFER_CHARACTERISTICS_PQ,
                                      image->gainMap, &diagnostics) != AVIF_RESULT_OK) {
            
            return -76;
        }
        // The helper computes ISO metadata in linear light from absolute PQ.
        // Describe the reconstructed HDR rendition with the same signaling.
        auto* map = image->gainMap;
        map->altColorPrimaries = image->colorPrimaries;
        map->altTransferCharacteristics = AVIF_TRANSFER_CHARACTERISTICS_PQ;
        map->altMatrixCoefficients = image->matrixCoefficients;
        map->altYUVRange = AVIF_RANGE_FULL;
        map->altDepth = depth;
        map->altPlaneCount = 3;
        map->altCLLI = clli;
    }
    // YUV and gain-map planes now own all pixels needed by the encoder.
    if(!complete_avif_color_metadata(image.get(),&base_rgb))return -77;
    std::vector<uint16_t>().swap(encoded);
    std::vector<uint8_t>().swap(encoded8);
    return write_avif(image.get(), path, quality);
}

// Quantize once, after transfer conversion, directly to the requested AV1 depth.
int encode_avif_f32(unsigned w,unsigned h,const float* rgba,uhdr_color_gamut_t gamut,
                    int mode,const char* path,StillEncodeQuality quality,const float* sdr_base,
                    const uint16_t* sdr_base_f16,std::vector<uint16_t>* mutable_sdr_base_f16) {
    if(!rgba||!path||!w||!h||!fits_working_image(w,h)||mode<0||mode>3)return -70;
    const size_t pixels=size_t(w)*h;
    const bool pq=mode==1,gain_map=mode==2,hlg=mode==3;
    auto* analysis=quality.analysis&&quality.analysis->matches(rgba,pixels,gamut)?quality.analysis:nullptr;
    const bool collect=pq&&analysis&&!analysis->pq_ready();
    std::array<PqAnalysisAccumulator,8> statistics{};
    const unsigned depth=quality.avif_depth(),maximum=(1u<<depth)-1;
    auto image=make_image(w,h,depth,gamut,pq,quality);
    if(!image)return -71;
    if(hlg)image->transferCharacteristics=AVIF_TRANSFER_CHARACTERISTICS_HLG;
    if(!pq&&!gain_map&&!hlg) {
        image->transferCharacteristics=static_cast<avifTransferCharacteristics>(still_gamma::cicp(quality.image_gamma));
        if(!set_sdr_profile(image.get(),gamut,UHDR_CT_SRGB,quality.image_gamma))return -77;
    }
    std::vector<uint16_t> encoded,hdr_codes;
    std::vector<uint8_t> encoded8;
    std::array<float,8> peaks{};std::array<double,8> averages{};
    const unsigned jobs=hdr_pixel_jobs(pixels);
    if(gain_map) {
        // Two-pass staging: pack SDR base (in-place when reusing mutable F16) and free
        // sdr_base before allocating hdr_codes, then pack PQ HDR and free linear.
        bool inplace_base=false;
        if(depth>8&&mutable_sdr_base_f16&&mutable_sdr_base_f16->size()==pixels*4) {
            encoded.swap(*mutable_sdr_base_f16);
            inplace_base=true;
        } else if(depth>8) {
            encoded.resize(pixels*4);
        } else {
            encoded8.resize(pixels*4);
        }
        hdr_parallel_pixels(pixels,jobs,[&](size_t begin,size_t end,unsigned){
            for(size_t i=begin;i<end;++i) {
                for(unsigned c=0;c<3;++c) {
                    float base;
                    if(inplace_base)base=half_to_float(encoded[i*4+c]);
                    else if(sdr_base_f16)base=half_to_float(sdr_base_f16[i*4+c]);
                    else if(sdr_base)base=sdr_base[i*4+c];
                    else base=rgba[i*4+c];
                    if(!std::isfinite(base))base=0;
                    base=std::clamp(base,0.f,kMaxLinear);
                    const float code=still_gamma::encode(base,quality.image_gamma);
                    const unsigned packed=static_cast<unsigned>(std::lround(code*maximum));
                    if(depth==8)encoded8[i*4+c]=static_cast<uint8_t>(packed);else encoded[i*4+c]=static_cast<uint16_t>(packed);
                }
                const float alpha=std::isfinite(rgba[i*4+3])?std::clamp(rgba[i*4+3],0.f,1.f):0.f;
                const unsigned packedAlpha=static_cast<unsigned>(std::lround(alpha*maximum));
                if(depth==8)encoded8[i*4+3]=static_cast<uint8_t>(packedAlpha);else encoded[i*4+3]=static_cast<uint16_t>(packedAlpha);
            }
        });
        if(quality.release_sdr_base)quality.release_sdr_base();
        hdr_codes.resize(pixels*4);
        hdr_parallel_pixels(pixels,jobs,[&](size_t begin,size_t end,unsigned job){
            float peak=0.f;double sum=0;
            for(size_t i=begin;i<end;++i) {
                float luminance=0;
                for(unsigned c=0;c<3;++c) {
                    float v=rgba[i*4+c];if(!std::isfinite(v))v=0;
                    v=std::clamp(v,0.f,kMaxLinear);
                    peak=std::max(peak,v);luminance=std::max(luminance,v);
                    hdr_codes[i*4+c]=static_cast<uint16_t>(std::lround(linear_to_pq_code(v)*65535.f));
                }
                sum+=luminance;
                const float alpha=std::isfinite(rgba[i*4+3])?std::clamp(rgba[i*4+3],0.f,1.f):0.f;
                hdr_codes[i*4+3]=static_cast<uint16_t>(std::lround(alpha*65535.f));
            }
            peaks[job]=peak;averages[job]=sum;
        });
    } else {
        bool opaque=quality.remove_alpha;
        if(!opaque) {
            std::array<uint8_t,8> flags{};
            flags.fill(1);
            hdr_parallel_pixels(pixels,jobs,[&](size_t begin,size_t end,unsigned job){
                for(size_t i=begin;i<end;++i) {
                    const float a=rgba[i*4+3];
                    if(!std::isfinite(a)||a<1.f){flags[job]=0;return;}
                }
            });
            opaque=true;
            for(unsigned job=0;job<jobs;++job)if(!flags[job]){opaque=false;break;}
        }
        if(avifImageAllocatePlanes(image.get(),AVIF_PLANES_YUV|(opaque?0:AVIF_PLANES_A))!=AVIF_RESULT_OK)return -75;
        constexpr unsigned kStripRows=64u;
        const size_t max_strip_samples=size_t(w)*std::min(h,kStripRows)*4;
        std::vector<uint16_t> strip16(depth>8?max_strip_samples:0);
        std::vector<uint8_t> strip8(depth==8?max_strip_samples:0);
        const auto* cached_hlg=(hlg&&analysis)?analysis->cached_light(18,depth):nullptr;
        const bool measure_hlg=hlg&&!cached_hlg;
        std::array<double,8> hlg_peaks{},hlg_sums{};
        for(unsigned y0=0;y0<h;y0+=kStripRows) {
            const unsigned rows=std::min(kStripRows,h-y0);
            const size_t row_jobs=hdr_pixel_jobs(size_t(w)*rows);
            hdr_parallel_pixels(rows,unsigned(row_jobs),[&](size_t begin,size_t end,unsigned job){
                float peak=0.f;double sum=0;
                double hp=0.,hs=0.;
                for(size_t dy=begin;dy<end;++dy) {
                    const size_t src_row=size_t(y0+dy)*w;
                    const size_t dst_row=dy*w;
                    for(unsigned x=0;x<w;++x) {
                        const size_t si=src_row+x;
                        const size_t di=dst_row+x;
                        float luminance=0,raw_peak=0.f,code_peak=0.f;
                        float hlg_rgb[3]={rgba[si*4],rgba[si*4+1],rgba[si*4+2]};
                        if(hlg)linear_to_hlg_rgb(hlg_rgb[0],hlg_rgb[1],hlg_rgb[2],gamut);
                        for(unsigned c=0;c<3;++c) {
                            float v=rgba[si*4+c];if(!std::isfinite(v))v=0;
                            if(collect)raw_peak=std::max(raw_peak,v);
                            v=std::clamp(v,0.f,kMaxLinear);
                            peak=std::max(peak,v);luminance=std::max(luminance,v);
                            const float code=hlg?hlg_rgb[c]:pq?linear_to_pq_code(v):still_gamma::encode(v,quality.image_gamma);
                            if(collect)code_peak=std::max(code_peak,code);
                            const unsigned packed=static_cast<unsigned>(std::lround(code*maximum));
                            if(depth==8)strip8[di*4+c]=static_cast<uint8_t>(packed);else strip16[di*4+c]=static_cast<uint16_t>(packed);
                        }
                        if(collect)statistics[job].observe(raw_peak,code_peak);
                        if(measure_hlg) {
                            const double nits=std::clamp(double(luminance)*kSdrWhiteNits,0.,1000.);
                            hp=std::max(hp,nits);hs+=nits;
                        }
                        sum+=luminance;
                        if(!opaque) {
                            const float alpha=std::isfinite(rgba[si*4+3])?std::clamp(rgba[si*4+3],0.f,1.f):0.f;
                            const unsigned packedAlpha=static_cast<unsigned>(std::lround(alpha*maximum));
                            if(depth==8)strip8[di*4+3]=static_cast<uint8_t>(packedAlpha);else strip16[di*4+3]=static_cast<uint16_t>(packedAlpha);
                        }
                    }
                }
                peaks[job]=std::max(peaks[job],peak);
                averages[job]+=sum;
                if(measure_hlg){hlg_peaks[job]=std::max(hlg_peaks[job],hp);hlg_sums[job]+=hs;}
            });
            avifCropRect rect{0,y0,w,rows};
            avifImage view{};
            if(avifImageSetViewRect(&view,image.get(),&rect)!=AVIF_RESULT_OK)return -75;
            auto strip_rgb=rgb_view(&view,depth==8?strip8.data():reinterpret_cast<uint8_t*>(strip16.data()),depth,depth==8?1:2);
            strip_rgb.ignoreAlpha=opaque?AVIF_TRUE:AVIF_FALSE;
            if(avifImageRGBToYUV(&view,&strip_rgb)!=AVIF_RESULT_OK)return -75;
        }
        std::vector<uint16_t>().swap(strip16);
        std::vector<uint8_t>().swap(strip8);
        if(collect)analysis->record_pq(statistics);
        if(pq) {
            avifContentLightLevelInformationBox clli{};
            clli.maxCLL=static_cast<uint16_t>(std::lround(*std::max_element(peaks.begin(),peaks.end())*kSdrWhiteNits));
            clli.maxPALL=static_cast<uint16_t>(std::lround(std::accumulate(averages.begin(),averages.end(),0.0)/pixels*kSdrWhiteNits));
            image->clli=clli;
        } else if(hlg) {
            if(cached_hlg) {
                image->clli.maxCLL=static_cast<uint16_t>(std::ceil(cached_hlg->peak));
                image->clli.maxPALL=static_cast<uint16_t>(std::ceil(cached_hlg->average));
            } else {
                const ContentLightLevels light{
                    *std::max_element(hlg_peaks.begin(),hlg_peaks.end()),
                    std::accumulate(hlg_sums.begin(),hlg_sums.end(),0.0)/pixels
                };
                image->clli.maxCLL=static_cast<uint16_t>(std::ceil(light.peak));
                image->clli.maxPALL=static_cast<uint16_t>(std::ceil(light.average));
                if(analysis)analysis->record_hlg(depth,light);
            }
        }
        if(quality.release_input)quality.release_input();
        return write_avif(image.get(),path,quality);
    }
    if(collect)analysis->record_pq(statistics);
    // Gain-map computation only reads the packed base and HDR codes. Retire
    // the float pair before libavif allocates its full-resolution scratch.
    if (gain_map && quality.release_input) {
        quality.release_input();
        analysis = nullptr;
    }
    avifContentLightLevelInformationBox clli{};
    clli.maxCLL=static_cast<uint16_t>(std::lround(*std::max_element(peaks.begin(),peaks.end())*kSdrWhiteNits));
    clli.maxPALL=static_cast<uint16_t>(std::lround(std::accumulate(averages.begin(),averages.end(),0.0)/pixels*kSdrWhiteNits));
    if(pq)image->clli=clli;
    auto base_rgb=rgb_view(image.get(),depth==8?encoded8.data():reinterpret_cast<uint8_t*>(encoded.data()),depth,depth==8?1:2);
    if(avifImageRGBToYUV(image.get(),&base_rgb)!=AVIF_RESULT_OK)return -75;
    if(gain_map) {
        image->gainMap=avifGainMapCreate();if(!image->gainMap)return -71;
        const unsigned scale=quality.avif_gain_map_scale();
        const unsigned map_depth=quality.avif_gain_map_depth();
        const avifPixelFormat map_fmt=quality.gain_map_rgb()?AVIF_PIXEL_FORMAT_YUV444:AVIF_PIXEL_FORMAT_YUV400;
        const bool map_lossless=quality.avif_gain_map_quality()==100;
        auto* map=image->gainMap;
        map->image=avifImageCreate((w+scale-1)/scale,(h+scale-1)/scale,map_depth,map_fmt);
        if(!map->image)return -71;
        map->image->matrixCoefficients=(map_lossless&&map_fmt!=AVIF_PIXEL_FORMAT_YUV400)?AVIF_MATRIX_COEFFICIENTS_IDENTITY:AVIF_MATRIX_COEFFICIENTS_BT709;
        map->image->yuvRange=AVIF_RANGE_FULL;
        auto hdr_rgb=rgb_view(image.get(),reinterpret_cast<uint8_t*>(hdr_codes.data()),16,2);
        avifDiagnostics diagnostics{};
        if(avifRGBImageComputeGainMap(&base_rgb,image->colorPrimaries,AVIF_TRANSFER_CHARACTERISTICS_SRGB,
            &hdr_rgb,image->colorPrimaries,AVIF_TRANSFER_CHARACTERISTICS_PQ,map,&diagnostics)!=AVIF_RESULT_OK)return -76;
        map->altColorPrimaries=image->colorPrimaries;
        map->altTransferCharacteristics=AVIF_TRANSFER_CHARACTERISTICS_PQ;
        map->altMatrixCoefficients=image->matrixCoefficients;
        map->altYUVRange=AVIF_RANGE_FULL;map->altDepth=depth;map->altPlaneCount=3;map->altCLLI=clli;
    }
    // Finish measuring the quantized RGB before AV1 allocates its working buffers.
    if(!prepare_color_metadata(image.get(),base_rgb,analysis))return -77;
    if (!gain_map && quality.release_input) quality.release_input();
    std::vector<uint16_t>().swap(hdr_codes);
    std::vector<uint16_t>().swap(encoded);
    std::vector<uint8_t>().swap(encoded8);
    return write_avif(image.get(),path,quality);
}

namespace {
template<class Sample>
void transpose_plane(const uint8_t* src, uint32_t src_row_bytes, uint8_t* dst, uint32_t dst_row_bytes,
                     unsigned w, unsigned h, unsigned orientation) {
    const unsigned out_w = (orientation >= 5) ? h : w;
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
                        const auto* srow = reinterpret_cast<const Sample*>(src + size_t(y) * src_row_bytes);
                        for (unsigned x = x0; x < x1; ++x) {
                            unsigned dx = x, dy = y;
                            switch (orientation) {
                            case 5: dx = y; dy = x; break;
                            case 6: dx = h - 1 - y; dy = x; break;
                            case 7: dx = h - 1 - y; dy = w - 1 - x; break;
                            case 8: dx = y; dy = w - 1 - x; break;
                            }
                            reinterpret_cast<Sample*>(dst + size_t(dy) * dst_row_bytes)[dx] = srow[x];
                        }
                    }
                }
            }
        });
    } else {
        hdr_parallel_pixels(h, hdr_pixel_jobs(size_t(w) * h), [&](size_t begin, size_t end, unsigned) {
            for (unsigned y = unsigned(begin); y < end; ++y) {
                const auto* srow = reinterpret_cast<const Sample*>(src + size_t(y) * src_row_bytes);
                for (unsigned x = 0; x < w; ++x) {
                    unsigned dx = x, dy = y;
                    switch (orientation) {
                    case 2: dx = out_w - 1 - x; break;
                    case 3: dx = out_w - 1 - x; dy = h - 1 - y; break;
                    case 4: dy = h - 1 - y; break;
                    }
                    reinterpret_cast<Sample*>(dst + size_t(dy) * dst_row_bytes)[dx] = srow[x];
                }
            }
        });
    }
}

Image orient_avif_image(Image& src, unsigned orientation) {
    if (!src || orientation == 1) return std::move(src);
    const unsigned out_w = (orientation >= 5) ? src->height : src->width;
    const unsigned out_h = (orientation >= 5) ? src->width : src->height;
    Image dst(avifImageCreate(out_w, out_h, src->depth, src->yuvFormat), avifImageDestroy);
    if (!dst) return Image(nullptr, avifImageDestroy);
    dst->colorPrimaries = src->colorPrimaries;
    dst->transferCharacteristics = src->transferCharacteristics;
    dst->matrixCoefficients = src->matrixCoefficients;
    dst->yuvRange = src->yuvRange;
    dst->alphaPremultiplied = src->alphaPremultiplied;
    const int planes = src->alphaPlane ? AVIF_PLANES_ALL : AVIF_PLANES_YUV;
    if (avifImageAllocatePlanes(dst.get(), planes) != AVIF_RESULT_OK) return Image(nullptr, avifImageDestroy);
    const unsigned shift_x = (src->yuvFormat == AVIF_PIXEL_FORMAT_YUV420 || src->yuvFormat == AVIF_PIXEL_FORMAT_YUV422) ? 1u : 0u;
    const unsigned shift_y = (src->yuvFormat == AVIF_PIXEL_FORMAT_YUV420) ? 1u : 0u;
    const bool sixteen = src->depth > 8;
    for (int p = 0; p < 3; ++p) {
        if (!src->yuvPlanes[p] || !dst->yuvPlanes[p]) continue;
        const unsigned pw = (p == 0) ? src->width : (src->width + shift_x) >> shift_x;
        const unsigned ph = (p == 0) ? src->height : (src->height + shift_y) >> shift_y;
        if (sixteen) transpose_plane<uint16_t>(src->yuvPlanes[p], src->yuvRowBytes[p], dst->yuvPlanes[p], dst->yuvRowBytes[p], pw, ph, orientation);
        else transpose_plane<uint8_t>(src->yuvPlanes[p], src->yuvRowBytes[p], dst->yuvPlanes[p], dst->yuvRowBytes[p], pw, ph, orientation);
    }
    if (src->alphaPlane && dst->alphaPlane) {
        if (sixteen) transpose_plane<uint16_t>(src->alphaPlane, src->alphaRowBytes, dst->alphaPlane, dst->alphaRowBytes, src->width, src->height, orientation);
        else transpose_plane<uint8_t>(src->alphaPlane, src->alphaRowBytes, dst->alphaPlane, dst->alphaRowBytes, src->width, src->height, orientation);
    }
    src.reset();
    return dst;
}
} // namespace

int encode_avif_gain_map_streaming(
    unsigned w, unsigned h, uhdr_color_gamut_t gamut, const char* path,
    StillEncodeQuality quality,
    const std::function<bool(unsigned y0, unsigned rows, std::vector<float>& hdr_strip, std::vector<float>* sdr_strip)>& read_strip,
    const std::function<void()>& release_source,
    bool source_opaque, unsigned orientation) {
    if (!path || !read_strip || !w || !h || !fits_working_image(w, h)) return -70;
    constexpr float kGainOffset = 1.f / 64.f;
    const size_t pixels = size_t(w) * h;
    const unsigned depth = quality.avif_depth();
    const unsigned maximum = (1u << depth) - 1;
    const unsigned scale = quality.avif_gain_map_scale();
    const unsigned map_w = 1 + (w - 1) / scale;
    const unsigned map_h = 1 + (h - 1) / scale;
    const size_t map_pixels = size_t(map_w) * map_h;
    const unsigned map_depth = quality.avif_gain_map_depth();
    const unsigned map_max = (1u << map_depth) - 1;
    const bool rgb_map = quality.gain_map_rgb();
    const unsigned map_channels = rgb_map ? 3u : 1u;
    const float yr = gamut == UHDR_CG_DISPLAY_P3 ? 0.2289746f : gamut == UHDR_CG_BT_2100 ? 0.2627f : 0.2126f;
    const float yb = gamut == UHDR_CG_DISPLAY_P3 ? 0.0792869f : gamut == UHDR_CG_BT_2100 ? 0.0593f : 0.0722f;
    const float yg = 1.f - yr - yb;

    auto image = make_image(w, h, depth, gamut, false, quality);
    if (!image) return -71;
    const bool omit_alpha = source_opaque || quality.remove_alpha;
    if (avifImageAllocatePlanes(image.get(), omit_alpha ? AVIF_PLANES_YUV : AVIF_PLANES_ALL) != AVIF_RESULT_OK) {
        return -71;
    }

    const unsigned align = (scale % 2 == 0) ? scale : scale * 2;
    const unsigned strip_rows = std::max(align, (256u / align) * align);
    const bool one_pass = (scale >= 2);
    const float inv_max = 1.f / float(maximum);
    std::vector<float> sdr_lin_lut(maximum + 1);
    std::vector<float> sdr_log2_lut(maximum + 1);
    for (unsigned i = 0; i <= maximum; ++i) {
        sdr_lin_lut[i] = srgb_eotf(float(i) * inv_max);
        sdr_log2_lut[i] = std::log2(sdr_lin_lut[i] + kGainOffset);
    }

    struct Range {
        std::array<float, 3> min{};
        std::array<float, 3> max{};
        float peak = 1.f;
        float raw_peak = 0.f;
        double sum = 0.0;
        bool opaque = true;
    };
    std::array<Range, 8> ranges{};
    std::vector<float> log_gain_avg;
    if (one_pass) log_gain_avg.assign(map_pixels * map_channels, 0.f);

    std::vector<float> hdr_strip, sdr_strip;
    std::vector<uint8_t> base_strip8(depth == 8 ? size_t(w) * strip_rows * 4 : 0);
    std::vector<uint16_t> base_strip16(depth > 8 ? size_t(w) * strip_rows * 4 : 0);

    auto quantize_sdr_val = [&](float v) -> unsigned {
        if (!std::isfinite(v)) v = 0.f;
        v = std::clamp(v, 0.f, kMaxLinear);
        return static_cast<unsigned>(still_gamma::encode(v, quality.image_gamma) * maximum + 0.5f);
    };
    auto log_gain_rgb = [&](const float alt_rgb[3], const unsigned base_code[3], unsigned c) {
        return std::log2(alt_rgb[c] + kGainOffset) - sdr_log2_lut[base_code[c]];
    };
    auto log_gain_mono = [&](const float alt_rgb[3], const unsigned base_code[3]) {
        const float alt = yr * alt_rgb[0] + yg * alt_rgb[1] + yb * alt_rgb[2];
        const float sdr = yr * sdr_lin_lut[base_code[0]] +
                          yg * sdr_lin_lut[base_code[1]] +
                          yb * sdr_lin_lut[base_code[2]];
        return std::log2((alt + kGainOffset) / (sdr + kGainOffset));
    };

    for (unsigned y0 = 0; y0 < h; y0 += strip_rows) {
        const unsigned rows = std::min(strip_rows, h - y0);
        if (!read_strip(y0, rows, hdr_strip, &sdr_strip)) return -76;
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
                            const unsigned dy = row - y0;
                            const size_t strip_row = size_t(dy) * w;
                            for (unsigned col = sx; col < sx_end; ++col) {
                                const size_t si = (strip_row + col) * 4;
                                const float* hdr_px = hdr_strip.data() + si;
                                const float* sdr_px = sdr_strip.data() + si;
                                const float alpha = std::isfinite(hdr_px[3]) ? std::clamp(hdr_px[3], 0.f, 1.f) : 0.f;
                                const unsigned packed_alpha = static_cast<unsigned>(alpha * maximum + 0.5f);
                                if (packed_alpha != maximum) range.opaque = false;
                                unsigned base_code[3];
                                float alt_rgb[3];
                                float lum = 0.f;
                                for (unsigned c = 0; c < 3; ++c) {
                                    float v = hdr_px[c];
                                    if (!std::isfinite(v)) v = 0.f;
                                    alt_rgb[c] = std::clamp(v, 0.f, kMaxLinear);
                                    range.raw_peak = std::max(range.raw_peak, alt_rgb[c]);
                                    lum = std::max(lum, alt_rgb[c]);
                                    base_code[c] = quantize_sdr_val(sdr_px[c]);
                                    if (depth == 8) base_strip8[si + c] = static_cast<uint8_t>(base_code[c]);
                                    else base_strip16[si + c] = static_cast<uint16_t>(base_code[c]);
                                }
                                if (depth == 8) base_strip8[si + 3] = static_cast<uint8_t>(packed_alpha);
                                else base_strip16[si + 3] = static_cast<uint16_t>(packed_alpha);
                                range.sum += lum;
                                if (!packed_alpha) continue;
                                range.peak = std::max(range.peak, lum);
                                if (rgb_map) {
                                    for (unsigned c = 0; c < 3; ++c) {
                                        const float gain = log_gain_rgb(alt_rgb, base_code, c);
                                        range.min[c] = std::min(range.min[c], gain);
                                        range.max[c] = std::max(range.max[c], gain);
                                        sum[c] += gain;
                                    }
                                } else {
                                    const float gain = log_gain_mono(alt_rgb, base_code);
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
                    const size_t strip_row = size_t(dy) * w;
                    for (unsigned x = 0; x < w; ++x) {
                        const size_t si = (strip_row + x) * 4;
                        const float* hdr_px = hdr_strip.data() + si;
                        const float* sdr_px = sdr_strip.data() + si;
                        const float alpha = std::isfinite(hdr_px[3]) ? std::clamp(hdr_px[3], 0.f, 1.f) : 0.f;
                        const unsigned packed_alpha = static_cast<unsigned>(alpha * maximum + 0.5f);
                        if (packed_alpha != maximum) range.opaque = false;
                        unsigned base_code[3];
                        float alt_rgb[3];
                        float lum = 0.f;
                        for (unsigned c = 0; c < 3; ++c) {
                            float v = hdr_px[c];
                            if (!std::isfinite(v)) v = 0.f;
                            alt_rgb[c] = std::clamp(v, 0.f, kMaxLinear);
                            range.raw_peak = std::max(range.raw_peak, alt_rgb[c]);
                            lum = std::max(lum, alt_rgb[c]);
                            base_code[c] = quantize_sdr_val(sdr_px[c]);
                            if (depth == 8) base_strip8[si + c] = static_cast<uint8_t>(base_code[c]);
                            else base_strip16[si + c] = static_cast<uint16_t>(base_code[c]);
                        }
                        if (depth == 8) base_strip8[si + 3] = static_cast<uint8_t>(packed_alpha);
                        else base_strip16[si + 3] = static_cast<uint16_t>(packed_alpha);
                        range.sum += lum;
                        if (!packed_alpha) continue;
                        range.peak = std::max(range.peak, lum);
                        if (rgb_map) {
                            for (unsigned c = 0; c < 3; ++c) {
                                const float gain = log_gain_rgb(alt_rgb, base_code, c);
                                range.min[c] = std::min(range.min[c], gain);
                                range.max[c] = std::max(range.max[c], gain);
                            }
                        } else {
                            const float gain = log_gain_mono(alt_rgb, base_code);
                            range.min[0] = std::min(range.min[0], gain);
                            range.max[0] = std::max(range.max[0], gain);
                        }
                    }
                }
            });
        }
        avifCropRect rect{0, y0, w, rows};
        avifImage view{};
        if (avifImageSetViewRect(&view, image.get(), &rect) != AVIF_RESULT_OK) return -75;
        avifRGBImage strip_rgb = rgb_view(&view, depth == 8 ? base_strip8.data() : reinterpret_cast<uint8_t*>(base_strip16.data()), depth, depth == 8 ? 1 : 2);
        strip_rgb.maxThreads = static_cast<int>(std::min(4u, strip_jobs));
        if (avifImageRGBToYUV(&view, &strip_rgb) != AVIF_RESULT_OK) return -75;
    }

    std::vector<uint8_t>().swap(base_strip8);
    std::vector<uint16_t>().swap(base_strip16);
    if (one_pass) {
        std::vector<float>().swap(hdr_strip);
        std::vector<float>().swap(sdr_strip);
        if (release_source) release_source();
    }

    auto range = ranges[0];
    for (unsigned job = 1; job < 8; ++job) {
        for (unsigned c = 0; c < map_channels; ++c) {
            range.min[c] = std::min(range.min[c], ranges[job].min[c]);
            range.max[c] = std::max(range.max[c], ranges[job].max[c]);
        }
        range.peak = std::max(range.peak, ranges[job].peak);
        range.raw_peak = std::max(range.raw_peak, ranges[job].raw_peak);
        range.sum += ranges[job].sum;
        range.opaque = range.opaque && ranges[job].opaque;
    }
    if (!rgb_map) {
        range.min[1] = range.min[2] = range.min[0];
        range.max[1] = range.max[2] = range.max[0];
    }
    constexpr float kDenom = 65536.f;
    for (unsigned c = 0; c < 3; ++c) {
        range.min[c] = std::floor(range.min[c] * kDenom) / kDenom;
        range.max[c] = std::ceil(range.max[c] * kDenom) / kDenom;
    }

    std::vector<uint8_t> gain8(map_depth == 8 ? map_pixels * map_channels : 0);
    std::vector<uint16_t> gain16(map_depth > 8 ? map_pixels * map_channels : 0);
    if (one_pass) {
        hdr_parallel_pixels(map_pixels, hdr_pixel_jobs(map_pixels), [&](size_t begin, size_t end, unsigned) {
            for (size_t i = begin; i < end; ++i) {
                for (unsigned c = 0; c < map_channels; ++c) {
                    const float avg = log_gain_avg[i * map_channels + c];
                    const float span = range.max[c] - range.min[c];
                    const float code = span > 0.f ? std::clamp((avg - range.min[c]) / span, 0.f, 1.f) : 0.f;
                    const unsigned packed = static_cast<unsigned>(code * map_max + 0.5f);
                    if (map_depth == 8) gain8[i * map_channels + c] = static_cast<uint8_t>(packed);
                    else gain16[i * map_channels + c] = static_cast<uint16_t>(packed);
                }
            }
        });
        std::vector<float>().swap(log_gain_avg);
    } else {
        for (unsigned y0 = 0; y0 < h; y0 += strip_rows) {
            const unsigned rows = std::min(strip_rows, h - y0);
            if (!read_strip(y0, rows, hdr_strip, &sdr_strip)) return -76;
            const size_t strip_pixels = size_t(w) * rows;
            hdr_parallel_pixels(rows, hdr_pixel_jobs(strip_pixels), [&](size_t begin, size_t end, unsigned) {
                for (unsigned dy = unsigned(begin); dy < end; ++dy) {
                    const size_t global_row = size_t(y0 + dy) * w;
                    const size_t strip_row = size_t(dy) * w;
                    for (unsigned x = 0; x < w; ++x) {
                        const size_t i = global_row + x;
                        const size_t si = (strip_row + x) * 4;
                        const float* hdr_px = hdr_strip.data() + si;
                        const float* sdr_px = sdr_strip.data() + si;
                        const float alpha = std::isfinite(hdr_px[3]) ? std::clamp(hdr_px[3], 0.f, 1.f) : 0.f;
                        const unsigned packed_alpha = static_cast<unsigned>(alpha * maximum + 0.5f);
                        float alt_rgb[3];
                        unsigned base_code[3];
                        for (unsigned c = 0; c < 3; ++c) {
                            float v = hdr_px[c];
                            if (!std::isfinite(v)) v = 0.f;
                            alt_rgb[c] = std::clamp(v, 0.f, kMaxLinear);
                            base_code[c] = quantize_sdr_val(sdr_px[c]);
                        }
                        for (unsigned c = 0; c < map_channels; ++c) {
                            const float avg = packed_alpha ? (rgb_map ? log_gain_rgb(alt_rgb, base_code, c)
                                                                      : log_gain_mono(alt_rgb, base_code)) : 0.f;
                            const float span = range.max[c] - range.min[c];
                            const float code = span > 0.f ? std::clamp((avg - range.min[c]) / span, 0.f, 1.f) : 0.f;
                            const unsigned packed = static_cast<unsigned>(code * map_max + 0.5f);
                            if (map_depth == 8) gain8[i * map_channels + c] = static_cast<uint8_t>(packed);
                            else gain16[i * map_channels + c] = static_cast<uint16_t>(packed);
                        }
                    }
                }
            });
        }
        std::vector<float>().swap(hdr_strip);
        std::vector<float>().swap(sdr_strip);
        if (release_source) release_source();
    }

    if (range.opaque && !omit_alpha) {
        avifImageFreePlanes(image.get(), AVIF_PLANES_A);
    }

    unsigned out_map_w = map_w, out_map_h = map_h;
    if (orientation != 1) {
        image = orient_avif_image(image, orientation);
        if (!image) return -71;
        if (map_depth == 8) orient_image(gain8, out_map_w, out_map_h, orientation, map_channels);
        else orient_image(gain16, out_map_w, out_map_h, orientation, map_channels);
    }

    image->gainMap = avifGainMapCreate();
    if (!image->gainMap) return -71;
    auto* map = image->gainMap;
    const avifPixelFormat map_fmt = rgb_map ? AVIF_PIXEL_FORMAT_YUV444 : AVIF_PIXEL_FORMAT_YUV400;
    const bool map_lossless = quality.avif_gain_map_quality() == 100;
    map->image = avifImageCreate(out_map_w, out_map_h, map_depth, map_fmt);
    if (!map->image) return -71;
    map->image->matrixCoefficients = (map_lossless && rgb_map) ? AVIF_MATRIX_COEFFICIENTS_IDENTITY : AVIF_MATRIX_COEFFICIENTS_BT709;
    map->image->yuvRange = AVIF_RANGE_FULL;
    if (!rgb_map) {
        if (avifImageAllocatePlanes(map->image, AVIF_PLANES_YUV) != AVIF_RESULT_OK) return -71;
        for (unsigned y = 0; y < out_map_h; ++y) {
            if (map_depth == 8) {
                std::memcpy(map->image->yuvPlanes[0] + size_t(y) * map->image->yuvRowBytes[0],
                            gain8.data() + size_t(y) * out_map_w, out_map_w);
            } else {
                std::memcpy(map->image->yuvPlanes[0] + size_t(y) * map->image->yuvRowBytes[0],
                            gain16.data() + size_t(y) * out_map_w, size_t(out_map_w) * 2);
            }
        }
    } else {
        avifRGBImage map_rgb{};
        avifRGBImageSetDefaults(&map_rgb, map->image);
        map_rgb.format = AVIF_RGB_FORMAT_RGB;
        map_rgb.depth = map_depth;
        const unsigned bytes_per_sample = map_depth > 8 ? 2u : 1u;
        map_rgb.pixels = map_depth == 8 ? gain8.data() : reinterpret_cast<uint8_t*>(gain16.data());
        map_rgb.rowBytes = out_map_w * 3u * bytes_per_sample;
        map_rgb.alphaPremultiplied = AVIF_FALSE;
        if (avifImageRGBToYUV(map->image, &map_rgb) != AVIF_RESULT_OK) return -75;
    }
    std::vector<uint8_t>().swap(gain8);
    std::vector<uint16_t>().swap(gain16);

    map->useBaseColorSpace = AVIF_TRUE;
    map->baseHdrHeadroom = {0, 1};
    avifDoubleToUnsignedFraction(std::log2(std::max(1.f, range.peak)), &map->alternateHdrHeadroom);
    for (unsigned c = 0; c < 3; ++c) {
        avifDoubleToSignedFraction(range.min[c], &map->gainMapMin[c]);
        avifDoubleToSignedFraction(range.max[c], &map->gainMapMax[c]);
        map->gainMapGamma[c] = {1, 1};
        map->baseOffset[c] = {1, 64};
        map->alternateOffset[c] = {1, 64};
    }
    avifContentLightLevelInformationBox clli{};
    clli.maxCLL = static_cast<uint16_t>(std::lround(range.raw_peak * kSdrWhiteNits));
    clli.maxPALL = static_cast<uint16_t>(std::lround((range.sum / double(pixels)) * kSdrWhiteNits));
    map->altColorPrimaries = image->colorPrimaries;
    map->altTransferCharacteristics = AVIF_TRANSFER_CHARACTERISTICS_PQ;
    map->altMatrixCoefficients = image->matrixCoefficients;
    map->altYUVRange = AVIF_RANGE_FULL;
    map->altDepth = depth;
    map->altPlaneCount = 3;
    map->altCLLI = clli;

    return write_avif(image.get(), path, quality);
}

int encode_avif_streaming(
    unsigned w, unsigned h, uhdr_color_gamut_t gamut, int mode, const char* path,
    StillEncodeQuality quality,
    const std::function<bool(unsigned y0, unsigned rows, std::vector<float>& strip)>& read_strip,
    const std::function<void()>& release_source,
    bool source_opaque, unsigned orientation) {
    if (!path || !read_strip || !w || !h || !fits_working_image(w, h) ||
        (mode != 0 && mode != 1 && mode != 3)) return -70;
    const size_t pixels = size_t(w) * h;
    const bool pq = mode == 1;
    const bool hlg = mode == 3;
    const unsigned depth = quality.avif_depth();
    const unsigned maximum = (1u << depth) - 1;
    auto image = make_image(w, h, depth, gamut, pq, quality);
    if (!image) return -71;
    if (hlg) image->transferCharacteristics = AVIF_TRANSFER_CHARACTERISTICS_HLG;
    if (!pq && !hlg) {
        image->transferCharacteristics = static_cast<avifTransferCharacteristics>(still_gamma::cicp(quality.image_gamma));
    }
    const bool omit_alpha = source_opaque || quality.remove_alpha;
    if (avifImageAllocatePlanes(image.get(), AVIF_PLANES_YUV | (omit_alpha ? 0 : AVIF_PLANES_A)) != AVIF_RESULT_OK) {
        return -75;
    }

    constexpr unsigned kStripRows = 64u;
    const size_t max_strip_samples = size_t(w) * std::min(h, kStripRows) * 4;
    std::vector<uint16_t> strip16(depth > 8 ? max_strip_samples : 0);
    std::vector<uint8_t> strip8(depth == 8 ? max_strip_samples : 0);
    std::vector<float> src_strip;
    std::array<float, 8> peaks{};
    std::array<double, 8> averages{};
    std::array<double, 8> hlg_peaks{}, hlg_sums{};
    std::array<uint8_t, 8> opaque_flags{};
    opaque_flags.fill(1);

    for (unsigned y0 = 0; y0 < h; y0 += kStripRows) {
        const unsigned rows = std::min(kStripRows, h - y0);
        if (!read_strip(y0, rows, src_strip)) return -76;
        const size_t row_jobs = hdr_pixel_jobs(size_t(w) * rows);
        hdr_parallel_pixels(rows, unsigned(row_jobs), [&](size_t begin, size_t end, unsigned job) {
            float peak = 0.f;
            double sum = 0.0, hp = 0.0, hs = 0.0;
            uint8_t local_opaque = opaque_flags[job];
            for (size_t dy = begin; dy < end; ++dy) {
                const size_t row_off = dy * w;
                for (unsigned x = 0; x < w; ++x) {
                    const size_t di = (row_off + x) * 4;
                    float luminance = 0.f;
                    float hlg_rgb[3] = {src_strip[di], src_strip[di + 1], src_strip[di + 2]};
                    if (hlg) linear_to_hlg_rgb(hlg_rgb[0], hlg_rgb[1], hlg_rgb[2], gamut);
                    for (unsigned c = 0; c < 3; ++c) {
                        float v = src_strip[di + c];
                        if (!std::isfinite(v)) v = 0.f;
                        v = std::clamp(v, 0.f, kMaxLinear);
                        peak = std::max(peak, v);
                        luminance = std::max(luminance, v);
                        const float code = hlg ? hlg_rgb[c] : pq ? linear_to_pq_code(v) : still_gamma::encode(v, quality.image_gamma);
                        const unsigned packed = static_cast<unsigned>(std::lround(code * maximum));
                        if (depth == 8) strip8[di + c] = static_cast<uint8_t>(packed);
                        else strip16[di + c] = static_cast<uint16_t>(packed);
                    }
                    if (hlg) {
                        const double nits = std::clamp(double(luminance) * kSdrWhiteNits, 0.0, 1000.0);
                        hp = std::max(hp, nits);
                        hs += nits;
                    }
                    sum += luminance;
                    if (!omit_alpha) {
                        const float raw_a = src_strip[di + 3];
                        if (!std::isfinite(raw_a) || raw_a < 1.f) local_opaque = 0;
                        const float alpha = std::isfinite(raw_a) ? std::clamp(raw_a, 0.f, 1.f) : 0.f;
                        const unsigned packed_a = static_cast<unsigned>(std::lround(alpha * maximum));
                        if (depth == 8) strip8[di + 3] = static_cast<uint8_t>(packed_a);
                        else strip16[di + 3] = static_cast<uint16_t>(packed_a);
                    }
                }
            }
            peaks[job] = std::max(peaks[job], peak);
            averages[job] += sum;
            if (hlg) {
                hlg_peaks[job] = std::max(hlg_peaks[job], hp);
                hlg_sums[job] += hs;
            }
            opaque_flags[job] = local_opaque;
        });
        avifCropRect rect{0, y0, w, rows};
        avifImage view{};
        if (avifImageSetViewRect(&view, image.get(), &rect) != AVIF_RESULT_OK) return -75;
        auto strip_rgb = rgb_view(&view, depth == 8 ? strip8.data() : reinterpret_cast<uint8_t*>(strip16.data()), depth, depth == 8 ? 1 : 2);
        strip_rgb.ignoreAlpha = omit_alpha ? AVIF_TRUE : AVIF_FALSE;
        if (avifImageRGBToYUV(&view, &strip_rgb) != AVIF_RESULT_OK) return -75;
    }

    std::vector<float>().swap(src_strip);
    std::vector<uint16_t>().swap(strip16);
    std::vector<uint8_t>().swap(strip8);
    if (release_source) release_source();

    if (!omit_alpha) {
        bool all_opaque = true;
        for (uint8_t flag : opaque_flags) {
            if (!flag) { all_opaque = false; break; }
        }
        if (all_opaque) avifImageFreePlanes(image.get(), AVIF_PLANES_A);
    }

    if (orientation >= 2 && orientation <= 8) {
        image = orient_avif_image(image, orientation);
        if (!image) return -71;
    }

    if (!pq && !hlg) {
        if (!set_sdr_profile(image.get(), gamut, UHDR_CT_SRGB, quality.image_gamma)) return -77;
    } else if (pq) {
        avifContentLightLevelInformationBox clli{};
        clli.maxCLL = static_cast<uint16_t>(std::lround(*std::max_element(peaks.begin(), peaks.end()) * kSdrWhiteNits));
        clli.maxPALL = static_cast<uint16_t>(std::lround(std::accumulate(averages.begin(), averages.end(), 0.0) / pixels * kSdrWhiteNits));
        image->clli = clli;
    } else if (hlg) {
        image->clli.maxCLL = static_cast<uint16_t>(std::ceil(*std::max_element(hlg_peaks.begin(), hlg_peaks.end())));
        image->clli.maxPALL = static_cast<uint16_t>(std::ceil(std::accumulate(hlg_sums.begin(), hlg_sums.end(), 0.0) / pixels));
    }

    return write_avif(image.get(), path, quality);
}
