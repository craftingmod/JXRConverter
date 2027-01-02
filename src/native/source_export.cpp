#include "image_orientation.h"
#include "avif_chroma.h"
#include "output_file.h"
#include "image_size.h"
// Derived from LocalViewer; see NOTICE and COPYING. Android entry points removed.
#include "codec_api.h"
#include "exif_metadata.h"
#include "hdr_parallel.h"
#include "regular_decode.h"
#include "heif_decode.h"
#include "gain_map.h"

#include "ultrahdr/jpegdecoderhelper.h"
#include "ultrahdr/jpegencoderhelper.h"
#include "ultrahdr/icc.h"
#include <avif/avif.h>
#include "skcms.h"
#include <jxl/decode_cxx.h>
#include <jxl/cms.h>
#include <jxl/resizable_parallel_runner_cxx.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <cstdio>
#include <memory>
#include <stdexcept>
#include <vector>

namespace {
using Image = std::unique_ptr<avifImage, decltype(&avifImageDestroy)>;
using Decoder = std::unique_ptr<avifDecoder, decltype(&avifDecoderDestroy)>;
using Uhdr = std::unique_ptr<uhdr_codec_private_t, void (*)(uhdr_codec_private_t*)>;
constexpr unsigned kLimit = AVIF_DEFAULT_IMAGE_SIZE_LIMIT;
bool ok(uhdr_error_info_t e) { return e.error_code == UHDR_CODEC_OK; }
// Source decoders expose RGBA even for inputs without alpha. Inspect only the
// alpha samples, retaining integer codes and custom ICC profiles when opaque.
bool opaque_rgba(const void* pixels,size_t count,unsigned bits,bool floating=false) {
    const auto* data=static_cast<const uint8_t*>(pixels);
    const unsigned bytes=bits>16?4:bits>8?2:1;
    for(size_t i=0;i<count;++i) {
        const auto* p=data+(i*4+3)*bytes;
        if(bytes==1) {if(*p!=255)return false;}
        else if(bytes==2) {
            uint16_t v;std::memcpy(&v,p,2);
            if(floating?!(half_to_float(v)>=1.f):v!=65535)return false;
        } else {float v;std::memcpy(&v,p,4);if(!(v>=1.f))return false;}
    }
    return true;
}

// Original EXIF orientation remains structural even when photographic EXIF is disabled.
unsigned orientation(const uint8_t* data, size_t size) {
    if (!data || size < 8) return 1;
    const bool le = data[0] == 'I' && data[1] == 'I';
    if (!le && !(data[0] == 'M' && data[1] == 'M')) return 1;
    auto u16 = [&](size_t p) -> uint32_t { return le ? data[p] | uint32_t(data[p+1]) << 8 : uint32_t(data[p]) << 8 | data[p+1]; };
    auto u32 = [&](size_t p) -> uint32_t { return le ? u16(p) | u16(p+2) << 16 : u16(p) << 16 | u16(p+2); };
    const size_t at = u32(4);
    if (at > size - 2) return 1;
    const size_t n = u16(at);
    if (n > (size - at - 2) / 12) return 1;
    for (size_t i=0; i<n; ++i) {
        const size_t p = at + 2 + 12*i;
        if (u16(p) == 0x112 && u16(p+2) == 3 && u32(p+4) == 1) {
            const auto v = u16(p+8); return v >= 1 && v <= 8 ? v : 1;
        }
    }
    return 1;
}
std::vector<uint8_t> orientation_exif(unsigned value) {
    return {'M','M',0,42,0,0,0,8,0,1,1,18,0,3,0,0,0,1,0,static_cast<uint8_t>(value),0,0,0,0,0,0};
}
uhdr_color_gamut_t gamut(int p) { return p == 9 ? UHDR_CG_BT_2100 : p == 12 ? UHDR_CG_DISPLAY_P3 : UHDR_CG_BT_709; }
int primary(uhdr_color_gamut_t p) { return p == UHDR_CG_BT_2100 ? 9 : p == UHDR_CG_DISPLAY_P3 ? 12 : 1; }
// AV1 stores 8/10/12-bit samples; only wider sources fall back to the configured AVIF depth.
unsigned avif_source_depth(unsigned bits, const StillEncodeQuality& quality) {
    return std::min(bits <= 8 ? 8u : bits <= 10 ? 10u : 12u,quality.avif_depth());
}

Image from_rgb(unsigned w, unsigned h, const void* pixels, bool sixteen, unsigned depth,
               int primaries, int transfer, StillEncodeQuality quality, bool map = false, bool gray = false) {
    const auto format=gray?AVIF_PIXEL_FORMAT_YUV400:
        avif_pixel_format(map?jxrc::AvifChroma::automatic:quality.avif_chroma);
    Image image(avifImageCreate(w,h,depth,format),avifImageDestroy);
    if (!image || !fits_working_image(w,h)) return Image(nullptr,avifImageDestroy);
    image->colorPrimaries = static_cast<avifColorPrimaries>(primaries);
    image->transferCharacteristics = static_cast<avifTransferCharacteristics>(transfer);
    // Identity keeps RGB codes exact only when lossless; lossy AV1 quantizes the U/V planes
    // harder, which would shift R and B. AV1 forbids identity for monochrome.
    image->matrixCoefficients = quality.avif_lossless() && !gray ? AVIF_MATRIX_COEFFICIENTS_IDENTITY :
        primaries == 9 ? AVIF_MATRIX_COEFFICIENTS_BT2020_NCL : AVIF_MATRIX_COEFFICIENTS_BT709;
    image->yuvRange = AVIF_RANGE_FULL;
    avifRGBImage rgb; avifRGBImageSetDefaults(&rgb,image.get());
    rgb.format = AVIF_RGB_FORMAT_RGBA; rgb.depth = sixteen ? 16 : 8;
    rgb.pixels = static_cast<uint8_t*>(const_cast<void*>(pixels)); rgb.rowBytes = w*4*(sixteen?2:1);
    if (avifImageRGBToYUV(image.get(),&rgb) != AVIF_RESULT_OK) image.reset();
    return image;
}
bool rgb_pixels(const avifImage* image, unsigned depth, std::vector<uint8_t>& pixels) {
    if (!image || !image->width || !image->height || !fits_working_image(image->width,image->height)) return false;
    pixels.resize(size_t(image->width)*image->height*4*(depth>8?2:1));
    avifRGBImage rgb; avifRGBImageSetDefaults(&rgb,image);
    rgb.format=AVIF_RGB_FORMAT_RGBA; rgb.depth=depth; rgb.alphaPremultiplied=AVIF_FALSE;
    rgb.pixels=pixels.data(); rgb.rowBytes=image->width*4*(depth>8?2:1);
    return avifImageYUVToRGB(image,&rgb)==AVIF_RESULT_OK;
}
std::vector<uint8_t> jpeg_icc(const void* input,size_t size) {
    const auto* data=static_cast<const uint8_t*>(input);
    struct Part {const uint8_t* data=nullptr;size_t size=0;};
    std::vector<Part> parts;size_t at=2,total=0;
    while(at+4<=size) {
        if(data[at++]!=255)break;
        while(at<size && data[at]==255)++at;
        if(at>=size)break;
        const unsigned marker=data[at++];if(marker==0xda || marker==0xd9)break;
        if(marker==1 || (marker>=0xd0 && marker<=0xd7))continue;
        if(at+2>size)break;
        const size_t length=size_t(data[at])<<8|data[at+1];
        if(length<2 || length>size-at)break;
        const auto* payload=data+at+2;
        if(marker==0xe2 && length>=16 && !std::memcmp(payload,"ICC_PROFILE\0",12)) {
            const unsigned sequence=payload[12],count=payload[13];
            if(!count || !sequence || sequence>count)return {};
            if(parts.empty())parts.resize(count);
            if(parts.size()!=count || parts[sequence-1].data)return {};
            parts[sequence-1]={payload+14,length-16};total+=length-16;
            if(total>16*1024*1024)return {};
        }
        at+=length;
    }
    std::vector<uint8_t> profile;profile.reserve(total);
    for(const auto& part:parts) {
        if(!part.data)return {};
        profile.insert(profile.end(),part.data,part.data+part.size);
    }
    return profile;
}

Image jpeg_image(const void* bytes,size_t size, StillEncodeQuality quality, bool map,
                 std::vector<uint8_t>* icc = nullptr, std::vector<uint8_t>* exif = nullptr,
                 unsigned max_edge = 0) {
    auto raster=decode_jpeg(static_cast<const uint8_t*>(bytes),size,false,false,max_edge);
    auto profile=std::move(raster.icc);
    const uint8_t prefix[]={'I','C','C','_','P','R','O','F','I','L','E',0,1,1};
    std::vector<uint8_t> tagged(prefix,prefix+sizeof(prefix));tagged.insert(tagged.end(),profile.begin(),profile.end());
    auto cg=ultrahdr::IccHelper::readIccColorGamut(tagged.data(),tagged.size());
    const bool gray_profile=profile.size()>=20 && !std::memcmp(profile.data()+16,"GRAY",4);
    auto image=from_rgb(raster.width,raster.height,raster.pixels.data(),false,8,map?2:primary(cg),map?2:!profile.empty()?2:13,quality,map,gray_profile||raster.gray);
    if (icc) *icc=std::move(profile);
    if (exif) *exif=std::move(raster.exif);
    return image;
}

bool is_apple_gainmap_jpeg(const void* map_data, size_t map_size) {
    if (!map_data || !map_size) return false;
    ultrahdr::JpegDecoderHelper helper;
    if (helper.parseImage(const_cast<void*>(map_data), map_size).error_code != UHDR_CODEC_OK) return false;
    if (helper.getIsoMetadataSize() > 0) return false;
    const auto* xmp_ptr = static_cast<const char*>(helper.getXMPPtr());
    const size_t xmp_size = helper.getXMPSize();
    if (!xmp_ptr || !xmp_size) return false;
    const std::string_view xmp(xmp_ptr, xmp_size);
    return xmp.find("HDRGainMapVersion") != std::string_view::npos &&
           xmp.find("hdrgm:") == std::string_view::npos;
}

// Apple HDRGainMap JPEGs apply linear gain 1 + (H - 1) * m^2.2 (libultrahdr#501 / #536)
// and prefer Exif MakerNote tag 33/48 headroom over XMP HDRGainMapHeadroom.
// Remap those codes into ISO 21496-1 log domain so every downstream consumer matches.
Image decode_jpeg_map_image(const void* map_data, size_t map_size, const std::vector<uint8_t>& exif,
                            const uhdr_gainmap_metadata_t& src_meta, StillEncodeQuality quality,
                            unsigned max_edge, std::vector<uint8_t>* map_icc,
                            uhdr_gainmap_metadata_t& out_meta, bool& remapped_apple) {
    out_meta = src_meta;
    remapped_apple = false;
    if (!is_apple_gainmap_jpeg(map_data, map_size)) {
        return jpeg_image(map_data, map_size, quality, true, map_icc, nullptr, max_edge);
    }
    float boost = 0.f;
    try {
        boost = apple_gainmap_headroom(exif);
    } catch (...) {
        boost = 0.f;
    }
    if (!std::isfinite(boost) || boost <= 1.f) {
        boost = std::isfinite(src_meta.hdr_capacity_max) ? std::max(1.f, src_meta.hdr_capacity_max) : 1.f;
    }
    auto raster = decode_jpeg(static_cast<const uint8_t*>(map_data), map_size, false, false, max_edge);
    if (raster.pixels.empty() || !raster.width || !raster.height) return Image(nullptr, avifImageDestroy);
    if (boost > 1.f) {
        const double log_boost = std::log(double(boost));
        uint8_t lut[256];
        for (unsigned i = 0; i < 256; ++i) {
            const double linear = std::pow(i / 255.0, 2.2);
            const double code = std::log1p((double(boost) - 1.0) * linear) / log_boost;
            lut[i] = uint8_t(std::lround(std::clamp(code, 0.0, 1.0) * 255.0));
        }
        const size_t count = size_t(raster.width) * raster.height;
        for (size_t i = 0; i < count; ++i) {
            for (unsigned c = 0; c < 3; ++c) {
                raster.pixels[i * 4 + c] = lut[raster.pixels[i * 4 + c]];
            }
        }
    }
    auto profile = std::move(raster.icc);
    const bool gray_profile = profile.size() >= 20 && !std::memcmp(profile.data() + 16, "GRAY", 4);
    auto image = from_rgb(raster.width, raster.height, raster.pixels.data(), false, 8, 2, 2,
                          quality, true, gray_profile || raster.gray);
    if (map_icc) *map_icc = std::move(profile);
    out_meta = {};
    for (unsigned c = 0; c < 3; ++c) {
        out_meta.min_content_boost[c] = 1.f;
        out_meta.max_content_boost[c] = boost;
        out_meta.gamma[c] = 1.f;
    }
    out_meta.hdr_capacity_min = 1.f;
    out_meta.hdr_capacity_max = boost;
    out_meta.use_base_cg = 1;
    remapped_apple = true;
    return image;
}

int write_rgb_jpeg(unsigned,unsigned,const void*,const StillSourceColor&,const char*,StillEncodeQuality);
int jpeg_to_integer(const void* data,size_t size,int target,const char* path,StillEncodeQuality quality,bool keep_exif,int* info) {
    auto raster=decode_jpeg(static_cast<const uint8_t*>(data),size,false,true);
    if(raster.cmyk && (target==3 || target==kWebpSourceTarget || (target==1 && raster.icc.empty())))
        raster=decode_jpeg(static_cast<const uint8_t*>(data),size);
    if (target == 1) quality.release_input = [&raster] { std::vector<uint8_t>().swap(raster.pixels); };
    return convert_regular_source(raster,target,path,quality,keep_exif,info);
}

Image jxl_image(const uint8_t* data,size_t size,int target,StillEncodeQuality quality,bool keep_exif,std::vector<uint8_t>& icc,
                 std::vector<uint8_t>& exif,bool& unsupported,const char* output,int& encoded_result,int* output_info) {
    unsupported=false;
    auto runner=JxlResizableParallelRunnerMake(nullptr);
    auto decoder=JxlDecoderMake(nullptr);if(!decoder || !runner)return Image(nullptr,avifImageDestroy);
    JxlDecoderSetParallelRunner(decoder.get(),JxlResizableParallelRunner,runner.get());
    if(JxlDecoderSubscribeEvents(decoder.get(),JXL_DEC_BASIC_INFO|JXL_DEC_COLOR_ENCODING|JXL_DEC_FULL_IMAGE)!=JXL_DEC_SUCCESS)
        return Image(nullptr,avifImageDestroy);
    const auto* cms=JxlGetDefaultCms();if(cms)JxlDecoderSetCms(decoder.get(),*cms);
    JxlDecoderSetUnpremultiplyAlpha(decoder.get(),JXL_TRUE);
    JxlDecoderSetInput(decoder.get(),data,size);JxlDecoderCloseInput(decoder.get());
    JxlBasicInfo info{};JxlColorEncoding color{};bool structured=false,complete=false;
    std::vector<uint8_t> pixels;
    std::vector<uint8_t> black;
    int black_index=-1;
    bool cmyk=false;
    JxlPixelFormat format{4,JXL_TYPE_UINT8,JXL_NATIVE_ENDIAN,0};
    for(;;) {
        const auto status=JxlDecoderProcessInput(decoder.get());
        if(status==JXL_DEC_BASIC_INFO) {
            if(JxlDecoderGetBasicInfo(decoder.get(),&info)!=JXL_DEC_SUCCESS || !fits_working_image(info.xsize,info.ysize))return Image(nullptr,avifImageDestroy);
            for(unsigned i=0;i<info.num_extra_channels;++i) {
                JxlExtraChannelInfo extra;
                if(JxlDecoderGetExtraChannelInfo(decoder.get(),i,&extra)!=JXL_DEC_SUCCESS)return Image(nullptr,avifImageDestroy);
                if(extra.type==JXL_CHANNEL_BLACK)black_index=static_cast<int>(i);
            }
            if(black_index>=0 && info.alpha_bits) {unsupported=true;return Image(nullptr,avifImageDestroy);}
            JxlResizableParallelRunnerSetThreads(runner.get(),std::min<size_t>(4,hdr_pixel_jobs(size_t(info.xsize)*info.ysize)));
            format.data_type=info.exponent_bits_per_sample && target==1?
                (info.bits_per_sample<=16?JXL_TYPE_FLOAT16:JXL_TYPE_FLOAT):info.bits_per_sample>8?JXL_TYPE_UINT16:JXL_TYPE_UINT8;
        } else if(status==JXL_DEC_COLOR_ENCODING) {
            structured=JxlDecoderGetColorAsEncodedProfile(decoder.get(),JXL_COLOR_PROFILE_TARGET_ORIGINAL,&color)==JXL_DEC_SUCCESS;
            const bool scrgb=structured && info.intensity_target==80.f && color.white_point==JXL_WHITE_POINT_D65 &&
                color.primaries==JXL_PRIMARIES_SRGB && color.transfer_function==JXL_TRANSFER_FUNCTION_LINEAR;
            if(target!=1 && (info.exponent_bits_per_sample || target==3) && (info.intensity_target>255.f || scrgb) &&
               (!structured || (color.transfer_function!=JXL_TRANSFER_FUNCTION_PQ && color.transfer_function!=JXL_TRANSFER_FUNCTION_HLG))) {
                unsupported=true;return Image(nullptr,avifImageDestroy);
            }
            size_t count=0;
            if(JxlDecoderGetICCProfileSize(decoder.get(),JXL_COLOR_PROFILE_TARGET_ORIGINAL,&count)!=JXL_DEC_SUCCESS || count>16*1024*1024)return Image(nullptr,avifImageDestroy);
            icc.resize(count);
            // Non-XYB samples already are in the original space (libjxl rejects re-targeting them);
            // XYB would otherwise decode an ICC-only original as linear sRGB.
            if(count && (JxlDecoderGetColorAsICCProfile(decoder.get(),JXL_COLOR_PROFILE_TARGET_ORIGINAL,icc.data(),icc.size())!=JXL_DEC_SUCCESS ||
                (!info.uses_original_profile && JxlDecoderSetOutputColorProfile(decoder.get(),nullptr,icc.data(),icc.size())!=JXL_DEC_SUCCESS)))return Image(nullptr,avifImageDestroy);
            cmyk=icc.size()>=20&&!std::memcmp(icc.data()+16,"CMYK",4);
            if(cmyk && (black_index<0||info.exponent_bits_per_sample)) {unsupported=true;return Image(nullptr,avifImageDestroy);}
        } else if(status==JXL_DEC_NEED_IMAGE_OUT_BUFFER) {
            size_t count=0;if(JxlDecoderImageOutBufferSize(decoder.get(),&format,&count)!=JXL_DEC_SUCCESS)return Image(nullptr,avifImageDestroy);
            pixels.resize(count);if(JxlDecoderSetImageOutBuffer(decoder.get(),&format,pixels.data(),pixels.size())!=JXL_DEC_SUCCESS)return Image(nullptr,avifImageDestroy);
            if(cmyk) {
                if(JxlDecoderExtraChannelBufferSize(decoder.get(),&format,&count,black_index)!=JXL_DEC_SUCCESS)return Image(nullptr,avifImageDestroy);
                black.resize(count);
                if(JxlDecoderSetExtraChannelBuffer(decoder.get(),&format,black.data(),black.size(),black_index)!=JXL_DEC_SUCCESS)return Image(nullptr,avifImageDestroy);
            }
        } else if(status==JXL_DEC_FULL_IMAGE) {
            complete=true;break;
        } else if(status==JXL_DEC_SUCCESS||status==JXL_DEC_ERROR||status==JXL_DEC_NEED_MORE_INPUT)break;
    }
    if(!complete)return Image(nullptr,avifImageDestroy);
    decoder.reset();
    runner.reset();
    if(cmyk) {
        const size_t stride=format.data_type==JXL_TYPE_UINT8?1:2;
        for(size_t i=0;i<size_t(info.xsize)*info.ysize;++i)std::memcpy(pixels.data()+(i*4+3)*stride,black.data()+i*stride,stride);
        if(target!=0&&target!=1) {
            skcms_ICCProfile profile;
            const uint16_t endian=1;
            const auto type=stride==1?skcms_PixelFormat_RGBA_8888:*reinterpret_cast<const uint8_t*>(&endian)?skcms_PixelFormat_RGBA_16161616LE:skcms_PixelFormat_RGBA_16161616BE;
            if(!skcms_Parse(icc.data(),icc.size(),&profile)||!skcms_Transform(pixels.data(),type,skcms_AlphaFormat_Unpremul,&profile,pixels.data(),type,skcms_AlphaFormat_Opaque,skcms_sRGB_profile(),size_t(info.xsize)*info.ysize))return Image(nullptr,avifImageDestroy);
            icc.clear();cmyk=false;structured=true;
            color={};color.color_space=JXL_COLOR_SPACE_RGB;color.white_point=JXL_WHITE_POINT_D65;
            color.primaries=JXL_PRIMARIES_SRGB;color.transfer_function=JXL_TRANSFER_FUNCTION_SRGB;
        }
    }
    if(quality.remove_alpha&&info.alpha_bits&&!opaque_rgba(pixels.data(),size_t(info.xsize)*info.ysize,
        format.data_type==JXL_TYPE_UINT8?8:format.data_type==JXL_TYPE_FLOAT?32:16,
        format.data_type==JXL_TYPE_FLOAT||format.data_type==JXL_TYPE_FLOAT16)) {
        encoded_result=-97;return Image(nullptr,avifImageDestroy);
    }
    int p=2,t=2;
    if(structured) {
        p=color.primaries==JXL_PRIMARIES_P3?(color.white_point==JXL_WHITE_POINT_DCI?11:12):static_cast<int>(color.primaries);
        t=color.transfer_function==JXL_TRANSFER_FUNCTION_GAMMA?
            (std::abs(color.gamma-1.0/2.2)<0.0001?4:std::abs(color.gamma-1.0/2.8)<0.0001?5:2):static_cast<int>(color.transfer_function);
    }
    const unsigned orient=jxl_exif_orientation(data,size,keep_exif?&exif:nullptr);
    const unsigned bytes_per_pixel=format.data_type==JXL_TYPE_UINT8?4:format.data_type==JXL_TYPE_FLOAT?16:8;
    orient_image(pixels,info.xsize,info.ysize,orient,bytes_per_pixel);
    if(orient!=1||info.orientation!=JXL_ORIENT_IDENTITY||regular_orientation(exif)!=1)
        prepare_export_exif(exif,info.xsize,info.ysize);
    else normalize_exif(exif);
    if(target==1) {
        StillSourceColor source;source.bits=info.bits_per_sample;source.exponent_bits=info.exponent_bits_per_sample;
        source.cmyk=cmyk;source.gray=info.num_color_channels==1;
        source.intensity_target=info.intensity_target;source.primaries=p;source.transfer=t;
        source.icc=icc.data();source.icc_size=icc.size();
        if(((t==16 || t==18) && (p==1 || p==9 || p==12)) ||
           (t==8 && p==1 && info.intensity_target==80.f))source.icc_size=0;
        quality.exif=exif.data();quality.exif_size=exif.size();
        quality.release_input = [&pixels] { std::vector<uint8_t>().swap(pixels); };
        const int result=encode_jxl_source(info.xsize,info.ysize,pixels.data(),info.bits_per_sample>8,source,output,quality);
        encoded_result=result==0?1:result;
        output_info[0]=info.xsize;output_info[1]=info.ysize;output_info[2]=0;output_info[3]=t;output_info[4]=static_cast<int>(std::ceil(info.intensity_target));
        return Image(nullptr,avifImageDestroy);
    }
    // An AVIF integer base cannot retain extended float/linear HDR verbatim.
    // Explicit HDR rendering remains available through the existing HDR targets.
    if(info.exponent_bits_per_sample && t!=16 && t!=18 && info.intensity_target>255.f) {
        unsupported=true;return Image(nullptr,avifImageDestroy);
    }
    if(target==3 || target==kWebpSourceTarget) {
        StillSourceColor source;source.bits=info.bits_per_sample>8?16:8;
        source.cmyk=cmyk;source.gray=info.num_color_channels==1;
        source.primaries=p;source.transfer=t;source.icc=icc.data();source.icc_size=icc.size();
        quality.exif=exif.data();quality.exif_size=exif.size();
        const bool sixteen=info.bits_per_sample>8;
        if(target==kWebpSourceTarget) {
            source.exponent_bits=info.exponent_bits_per_sample;
            encoded_result=encode_webp_source(info.xsize,info.ysize,pixels.data(),sixteen,source,output,quality);
            unsupported=encoded_result==0;
        } else {
            const int rc=encode_png_source(info.xsize,info.ysize,pixels.data(),sixteen,source,output,quality);
            encoded_result=rc==0?1:rc;
        }
        output_info[0]=info.xsize;output_info[1]=info.ysize;output_info[2]=0;output_info[3]=t;
        return Image(nullptr,avifImageDestroy);
    }
    const bool gain_map = (target == 0 || target == 2) && !info.have_animation && has_jxl_gain_map(data, size);
    if(target==0 && !gain_map) {
        StillSourceColor source;source.bits=info.bits_per_sample>8?16:8;
        source.cmyk=cmyk;source.gray=info.num_color_channels==1;
        source.primaries=p;source.transfer=t;source.icc=icc.data();source.icc_size=icc.size();
        quality.exif=exif.data();quality.exif_size=exif.size();
        encoded_result=write_rgb_jpeg(info.xsize,info.ysize,pixels.data(),source,output,quality);
        output_info[0]=info.xsize;output_info[1]=info.ysize;output_info[2]=0;output_info[3]=t;
        if(!encoded_result)unsupported=true;
        return Image(nullptr,avifImageDestroy);
    }
    const bool gray=icc.size()>=20 && !std::memcmp(icc.data()+16,"GRAY",4);
    const unsigned base_depth=target==0?8u:avif_source_depth(info.bits_per_sample,quality);
    auto image=from_rgb(info.xsize,info.ysize,pixels.data(),info.bits_per_sample>8,base_depth,p,t,quality,false,gray);
    if(image && !icc.empty() && avifImageSetProfileICC(image.get(),icc.data(),icc.size())!=AVIF_RESULT_OK)image.reset();
    // libjxl already applied orientation to the pixels.
    if(image && image->exif.size)avifRWDataFree(&image->exif);
    if(image && gain_map) {
        auto* gm = avifGainMapCreate();
        if(!gm)return Image(nullptr,avifImageDestroy);
        image->gainMap = gm;
        std::vector<float> gain_codes;
        unsigned gw = 0, gh = 0, gain_bits = 0;
        bool gain_gray = false;
        if(!decode_jxl_gain_map_for_export(data,size,gm,gain_codes,gw,gh,gain_bits,gain_gray,p))
            return Image(nullptr,avifImageDestroy);
        const bool gain_sixteen = target == 2 && gain_bits > 8;
        const size_t map_pixels = size_t(gw) * gh;
        std::vector<uint8_t> gain_rgba(map_pixels * 4 * (gain_sixteen ? 2 : 1));
        if(gain_sixteen) {
            for(size_t i = 0; i < map_pixels; ++i) {
                uint16_t rgba16[4]{
                    static_cast<uint16_t>(std::lround(gain_codes[i * 3] * 65535.f)),
                    static_cast<uint16_t>(std::lround(gain_codes[i * 3 + 1] * 65535.f)),
                    static_cast<uint16_t>(std::lround(gain_codes[i * 3 + 2] * 65535.f)),
                    65535u
                };
                std::memcpy(gain_rgba.data() + i * 8, rgba16, 8);
            }
        } else {
            for(size_t i = 0; i < map_pixels; ++i) {
                gain_rgba[i * 4 + 0] = static_cast<uint8_t>(std::lround(gain_codes[i * 3] * 255.f));
                gain_rgba[i * 4 + 1] = static_cast<uint8_t>(std::lround(gain_codes[i * 3 + 1] * 255.f));
                gain_rgba[i * 4 + 2] = static_cast<uint8_t>(std::lround(gain_codes[i * 3 + 2] * 255.f));
                gain_rgba[i * 4 + 3] = 255u;
            }
        }
        if(orient != 1) orient_image(gain_rgba, gw, gh, orient, gain_sixteen ? 8 : 4);
        const unsigned map_depth = gain_sixteen ? avif_source_depth(gain_bits, quality) : 8u;
        auto map = from_rgb(gw, gh, gain_rgba.data(), gain_sixteen, map_depth, 2, 2, quality, true, gain_gray);
        if(!map)return Image(nullptr,avifImageDestroy);
        gm->image = map.release();
    }
    return image;
}

bool from_uhdr_metadata(const uhdr_gainmap_metadata_t& src,avifGainMap* dst,int base_primary) {
    for(unsigned c=0;c<3;++c) {
        if (!avifDoubleToSignedFraction(std::log2(src.min_content_boost[c]),&dst->gainMapMin[c]) ||
            !avifDoubleToSignedFraction(std::log2(src.max_content_boost[c]),&dst->gainMapMax[c]) ||
            !avifDoubleToUnsignedFraction(src.gamma[c],&dst->gainMapGamma[c]) ||
            !avifDoubleToSignedFraction(src.offset_sdr[c],&dst->baseOffset[c]) ||
            !avifDoubleToSignedFraction(src.offset_hdr[c],&dst->alternateOffset[c])) return false;
    }
    if (!avifDoubleToUnsignedFraction(std::log2(src.hdr_capacity_min),&dst->baseHdrHeadroom) ||
        !avifDoubleToUnsignedFraction(std::log2(src.hdr_capacity_max),&dst->alternateHdrHeadroom)) return false;
    dst->useBaseColorSpace=src.use_base_cg?AVIF_TRUE:AVIF_FALSE;
    dst->altColorPrimaries=static_cast<avifColorPrimaries>(base_primary);
    dst->altTransferCharacteristics=AVIF_TRANSFER_CHARACTERISTICS_PQ;
    dst->altMatrixCoefficients=AVIF_MATRIX_COEFFICIENTS_BT709;
    dst->altYUVRange=AVIF_RANGE_FULL;dst->altDepth=16;dst->altPlaneCount=3;
    return true;
}
template<typename T> double fraction(T v) { return v.d ? double(v.n)/v.d : NAN; }
bool to_uhdr_metadata(const avifImage* base,uhdr_gainmap_metadata_t& dst) {
    const auto* src=base->gainMap;
    // Ultra HDR JPEG cannot represent an HDR base or arbitrary alternate ICC/primaries.
    if (!src || fraction(src->baseHdrHeadroom)>fraction(src->alternateHdrHeadroom)) return false;
    for(unsigned c=0;c<3;++c) {
        dst.min_content_boost[c]=static_cast<float>(std::exp2(fraction(src->gainMapMin[c])));
        dst.max_content_boost[c]=static_cast<float>(std::exp2(fraction(src->gainMapMax[c])));
        dst.gamma[c]=static_cast<float>(fraction(src->gainMapGamma[c]));
        dst.offset_sdr[c]=static_cast<float>(fraction(src->baseOffset[c]));dst.offset_hdr[c]=static_cast<float>(fraction(src->alternateOffset[c]));
    }
    dst.hdr_capacity_min=static_cast<float>(std::exp2(fraction(src->baseHdrHeadroom)));
    dst.hdr_capacity_max=static_cast<float>(std::exp2(fraction(src->alternateHdrHeadroom)));dst.use_base_cg=src->useBaseColorSpace;
    return true;
}
bool downsize_map(avifImage* base,unsigned scale) {
    if (!base->gainMap || !base->gainMap->image) return true;
    auto* map=base->gainMap->image;
    if(scale<=1)return true;
    const double factor=std::min({1.0,double((base->width+scale-1)/scale)/map->width,
        double((base->height+scale-1)/scale)/map->height});
    const unsigned w=std::max(1u,static_cast<unsigned>(std::floor(map->width*factor)));
    const unsigned h=std::max(1u,static_cast<unsigned>(std::floor(map->height*factor)));
    if (w==map->width && h==map->height) return true;
    avifDiagnostics diag{};
    return avifImageScale(map,w,h,&diag)==AVIF_RESULT_OK;
}
// ISO gain-map CICP is sufficient when it is equivalent to the source ICC.
// Keep RGB and gain-map math unchanged; never strip a custom profile by guessing.
bool gain_map_cicp(avifImage* image) {
    if(!image->gainMap || !image->icc.size)return true;
    skcms_ICCProfile source{};
    if(!skcms_Parse(image->icc.data,image->icc.size,&source))return false;
    for(auto cg : {UHDR_CG_BT_709,UHDR_CG_DISPLAY_P3,UHDR_CG_BT_2100}) {
        auto profile=ultrahdr::IccHelper::writeIccProfile(UHDR_CT_SRGB,cg);
        skcms_ICCProfile standard{};
        if(profile && profile->getLength()>ultrahdr::kICCIdentifierSize &&
           skcms_Parse(static_cast<const uint8_t*>(profile->getData())+ultrahdr::kICCIdentifierSize,
                       profile->getLength()-ultrahdr::kICCIdentifierSize,&standard) &&
           skcms_ApproximatelyEqualProfiles(&source,&standard)) {
            image->colorPrimaries=static_cast<avifColorPrimaries>(primary(cg));
            image->transferCharacteristics=AVIF_TRANSFER_CHARACTERISTICS_SRGB;
            if(image->gainMap->altColorPrimaries==0 || image->gainMap->altColorPrimaries==2)image->gainMap->altColorPrimaries=image->colorPrimaries;
            avifRWDataFree(&image->icc);return true;
        }
    }
    return false;
}

int write_avif_source(avifImage* image,const char* path,StillEncodeQuality quality) {
    if(!complete_avif_color_metadata(image,nullptr,true))return -81;
    if (quality.exif_size && avifImageSetMetadataExif(image,quality.exif,quality.exif_size)!=AVIF_RESULT_OK) return -81;
    std::unique_ptr<avifEncoder,decltype(&avifEncoderDestroy)> encoder(avifEncoderCreate(),avifEncoderDestroy);
    if(!encoder)return -81;
    encoder->codecChoice=AVIF_CODEC_CHOICE_AOM;encoder->quality=quality.avif();
    encoder->qualityAlpha=AVIF_QUALITY_LOSSLESS;encoder->qualityGainMap=quality.avif_gain_map_quality();
    encoder->speed=quality.avif_speed;encoder->maxThreads=std::min(4u,hdr_pixel_jobs(size_t(image->width)*image->height));encoder->autoTiling=AVIF_TRUE;
    avifRWData bytes=AVIF_DATA_EMPTY;
    const auto rc=avifEncoderWrite(encoder.get(),image,&bytes);
    if(rc!=AVIF_RESULT_OK) {avifRWDataFree(&bytes);return -82;}
    const bool good=write_output_bytes(path,bytes.data,bytes.size);
    avifRWDataFree(&bytes);return good?1:-83;
}
bool jpeg_encode_raw(uhdr_raw_image_t& raw,int quality,const std::vector<uint8_t>& icc,std::vector<uint8_t>& out) {
    // The RGB helper encodes 4:4:4, never 4:2:0.
    ultrahdr::JpegEncoderHelper enc;
    const bool split=icc.size()>65533;
    if(!ok(enc.compressImage(&raw,quality,split?nullptr:icc.data(),split?0:icc.size())))return false;
    const auto bytes=enc.getCompressedImage();
    out.assign(static_cast<const uint8_t*>(bytes.data),static_cast<const uint8_t*>(bytes.data)+bytes.data_sz);
    if(split) {
        constexpr size_t part_size=65519;
        const size_t raw_size=icc.size()-14,count=(raw_size+part_size-1)/part_size;
        if(count>255)return false;
        std::vector<uint8_t> markers;
        for(size_t part=0;part<count;++part) {
            const size_t at=part*part_size,n=std::min(part_size,raw_size-at),length=n+16;
            markers.insert(markers.end(),{255,226,static_cast<uint8_t>(length>>8),static_cast<uint8_t>(length)});
            markers.insert(markers.end(),icc.begin(),icc.begin()+12);
            markers.push_back(static_cast<uint8_t>(part+1));markers.push_back(static_cast<uint8_t>(count));
            markers.insert(markers.end(),icc.begin()+14+at,icc.begin()+14+at+n);
        }
        out.insert(out.begin()+2,markers.begin(),markers.end());
    }
    return true;
}
bool jpeg_compress(const avifImage* image,int quality,bool base,std::vector<uint8_t>& out,const avifImage* gain_owner=nullptr) {
    std::vector<uint8_t> rgba;
    if(!rgb_pixels(image,8,rgba))return false;
    // Compact in place; libultrahdr's RGB JPEG encoder consumes three channels.
    for (size_t i=0;i<size_t(image->width)*image->height;++i) {
        rgba[i*3]=rgba[i*4];rgba[i*3+1]=rgba[i*4+1];rgba[i*3+2]=rgba[i*4+2];
    }
    uhdr_raw_image_t raw{};raw.fmt=UHDR_IMG_FMT_24bppRGB888;raw.cg=gamut(image->colorPrimaries);
    raw.ct=UHDR_CT_SRGB;raw.range=UHDR_CR_FULL_RANGE;raw.w=image->width;raw.h=image->height;
    raw.planes[0]=rgba.data();raw.stride[0]=image->width;
    std::vector<uint8_t> icc;
    if(base || gain_owner) {
        const auto* profile_data=image->icc.data;size_t profile_size=image->icc.size;
        int profile_primaries=image->colorPrimaries;
        if(gain_owner) {
            const auto* gm=gain_owner->gainMap;
            profile_data=gm->altICC.data;profile_size=gm->altICC.size;
            profile_primaries=gm->altColorPrimaries;
            if(profile_primaries==0 || profile_primaries==2)profile_primaries=gain_owner->colorPrimaries;
            if(!profile_size && gm->useBaseColorSpace && gain_owner->icc.size) {
                profile_data=gain_owner->icc.data;profile_size=gain_owner->icc.size;
            }
        }
        if(profile_size) {
            const uint8_t prefix[]={'I','C','C','_','P','R','O','F','I','L','E',0,1,1};
            icc.assign(prefix,prefix+sizeof(prefix));icc.insert(icc.end(),profile_data,profile_data+profile_size);
        } else {
            auto p=ultrahdr::IccHelper::writeIccProfile(gain_owner || image->transferCharacteristics==8?UHDR_CT_LINEAR:UHDR_CT_SRGB,gamut(profile_primaries));
            if(p)icc.assign(static_cast<const uint8_t*>(p->getData()),static_cast<const uint8_t*>(p->getData())+p->getLength());
        }
    }
    return jpeg_encode_raw(raw,quality,icc,out);
}
unsigned image_orientation(const avifImage* image) {
    const unsigned rotation[]={1,8,3,6};
    unsigned result=(image->transformFlags & AVIF_TRANSFORM_IROT)?rotation[image->irot.angle%4]:1;
    if(image->transformFlags & AVIF_TRANSFORM_IMIR) {
        const unsigned vertical[]={0,2,1,4,3,6,5,8,7};
        const unsigned horizontal[]={0,4,3,2,1,8,7,6,5};
        result=(image->imir.axis==0?horizontal:vertical)[result];
    }
    return result;
}
std::vector<uint8_t> with_orientation(const uint8_t* data,size_t size,unsigned value) {
    if(!data || size<8)return orientation_exif(value);
    std::vector<uint8_t> bytes(data,data+size);
    size_t offset=0;
    if(avifGetExifOrientationOffset(bytes.data(),bytes.size(),&offset)!=AVIF_RESULT_OK)return orientation_exif(value);
    if(offset<bytes.size()){bytes[offset]=value;return bytes;}
    const bool le=bytes[0]=='I';
    auto u16=[&](size_t p)->uint32_t{return le?bytes[p]|uint32_t(bytes[p+1])<<8:uint32_t(bytes[p])<<8|bytes[p+1];};
    auto u32=[&](size_t p)->uint32_t{return le?u16(p)|u16(p+2)<<16:u16(p)<<16|u16(p+2);};
    auto set16=[&](size_t p,uint32_t v){bytes[p]=le?v&255:v>>8;bytes[p+1]=le?v>>8:v&255;};
    auto set32=[&](size_t p,uint32_t v){if(le){set16(p,v);set16(p+2,v>>16);}else{set16(p,v>>16);set16(p+2,v);}};
    const size_t root=u32(4);if(root>size-2)return orientation_exif(value);
    const size_t n=u16(root);if(n>=65535 || n>(size-root-2)/12)return orientation_exif(value);
    const size_t next=root+2+n*12;
    const uint32_t next_ifd=next<=size-4?u32(next):0;
    const size_t fresh=(size+1)&~size_t(1);
    bytes.resize(fresh+2+(n+1)*12+4,0);
    std::memcpy(bytes.data()+fresh+2,bytes.data()+root+2,n*12);
    set16(fresh,static_cast<uint32_t>(n+1));const size_t entry=fresh+2+n*12;
    set16(entry,0x112);set16(entry+2,3);set32(entry+4,1);set16(entry+8,value);
    set32(fresh+2+(n+1)*12,next_ifd);set32(4,static_cast<uint32_t>(fresh));return bytes;
}

bool opaque_alpha(const avifImage* image) {
    if(!image->alphaPlane)return true;
    const uint32_t maximum=(1u<<image->depth)-1;
    for(uint32_t y=0;y<image->height;++y)for(uint32_t x=0;x<image->width;++x) {
        const auto* row=image->alphaPlane+size_t(y)*image->alphaRowBytes;
        const uint32_t alpha=image->depth>8?reinterpret_cast<const uint16_t*>(row)[x]:row[x];
        if(alpha!=maximum)return false;
    }
    return true;
}
bool insert_jpeg_exif(std::vector<uint8_t>& jpeg,const StillEncodeQuality& quality) {
    if(!quality.exif_size)return true;
    if(quality.exif_size>65527)return false;
    const size_t length=quality.exif_size+8;
    std::vector<uint8_t> marker={255,225,static_cast<uint8_t>(length>>8),static_cast<uint8_t>(length),'E','x','i','f',0,0};
    marker.insert(marker.end(),quality.exif,quality.exif+quality.exif_size);
    jpeg.insert(jpeg.begin()+2,marker.begin(),marker.end());return true;
}
// Integer RGB goes straight to the JPEG codec. Quantize wider samples once,
// at the 8-bit JPEG boundary; alpha compositing requires the render path.
int write_rgb_jpeg(unsigned w,unsigned h,const void* pixels,const StillSourceColor& color,
                   const char* path,StillEncodeQuality quality) {
    if(!pixels || !w || !h || !fits_working_image(w,h))return -94;
    if(color.cmyk) {
        if(!color.bits || color.bits>16 || color.channels!=4)return -94;
        return encode_cmyk_jpeg(w,h,static_cast<const uint8_t*>(pixels),color,path,quality);
    }
    if(!color.icc_size && color.transfer!=13 && color.transfer!=8)return 0;
    const bool wide=color.bits>8,alpha=color.channels==2||color.channels==4;
    const bool gray=color.gray || color.channels<=2 || (color.icc_size>=20 && !std::memcmp(color.icc+16,"GRAY",4));
    auto sample=[&](size_t i)->unsigned {
        if(!wide)return static_cast<const uint8_t*>(pixels)[i];
        uint16_t value;std::memcpy(&value,static_cast<const uint8_t*>(pixels)+i*2,2);return value;
    };
    const unsigned maximum=wide?65535:255;
    if(alpha)for(size_t i=0;i<size_t(w)*h;++i)if(sample(i*color.channels+color.channels-1)!=maximum)return 0;
    const bool direct=!wide && color.channels==(gray?1u:3u);
    std::vector<uint8_t> rgb;
    if(!direct) {
        rgb.resize(size_t(w)*h*(gray?1:3));
        for(size_t i=0;i<size_t(w)*h;++i)for(unsigned c=0;c<(gray?1u:3u);++c) {
            const unsigned value=sample(i*color.channels+(color.channels<=2?0:c));
            rgb[i*(gray?1:3)+c]=static_cast<uint8_t>((value*255u+maximum/2)/maximum);
        }
    }
    std::vector<uint8_t> icc;
    if(color.icc_size) {
        const uint8_t prefix[]={'I','C','C','_','P','R','O','F','I','L','E',0,1,1};
        icc.assign(prefix,prefix+sizeof(prefix));icc.insert(icc.end(),color.icc,color.icc+color.icc_size);
    } else if(!gray) {
        auto profile=ultrahdr::IccHelper::writeIccProfile(color.transfer==8?UHDR_CT_LINEAR:UHDR_CT_SRGB,gamut(color.primaries));
        if(profile)icc.assign(static_cast<const uint8_t*>(profile->getData()),static_cast<const uint8_t*>(profile->getData())+profile->getLength());
    }
    uhdr_raw_image_t raw{};raw.fmt=gray?UHDR_IMG_FMT_8bppYCbCr400:UHDR_IMG_FMT_24bppRGB888;
    raw.cg=gamut(color.primaries);raw.ct=color.transfer==8?UHDR_CT_LINEAR:UHDR_CT_SRGB;
    raw.range=UHDR_CR_FULL_RANGE;raw.w=w;raw.h=h;raw.planes[0]=direct?const_cast<void*>(pixels):rgb.data();raw.stride[0]=w;
    std::vector<uint8_t> encoded;if(!jpeg_encode_raw(raw,quality.jpeg(),icc,encoded))return -86;
    std::vector<uint8_t> structural;
    if(!quality.exif_size && color.orientation!=1) {structural=orientation_exif(color.orientation);quality.exif=structural.data();quality.exif_size=structural.size();}
    if(!insert_jpeg_exif(encoded,quality))return -87;
    return write_output_bytes(path,encoded.data(),encoded.size())?1:-83;
}
int write_source_jpeg(const avifImage* image,const char* path,StillEncodeQuality quality) {
    // JPEG without a gain map needs the existing render path for absolute HDR
    // and alpha compositing. SDR source codes must not be gamma-encoded again.
    if(image->transferCharacteristics==16 || image->transferCharacteristics==18 ||
       (!image->icc.size && image->transferCharacteristics!=13 && image->transferCharacteristics!=8) ||
       (image->transformFlags & AVIF_TRANSFORM_CLAP) || !opaque_alpha(image))return 0;
    std::vector<uint8_t> oriented;
    if(image->transformFlags & (AVIF_TRANSFORM_IROT|AVIF_TRANSFORM_IMIR)) {
        oriented=with_orientation(quality.exif,quality.exif_size,image_orientation(image));
        quality.exif=oriented.data();quality.exif_size=oriented.size();
    }
    std::vector<uint8_t> encoded;
    if(!jpeg_compress(image,quality.jpeg(),true,encoded))return -86;
    if(!insert_jpeg_exif(encoded,quality))return -87;
    return write_output_bytes(path,encoded.data(),encoded.size())?1:-83;
}

int write_gainmap_jpeg(avifImage* image,const char* path,StillEncodeQuality quality,
                      const uint8_t* original_map=nullptr,size_t original_map_size=0) {
    if(image->transferCharacteristics!=AVIF_TRANSFER_CHARACTERISTICS_SRGB && image->icc.size==0)return -84;
    if(image->transformFlags & AVIF_TRANSFORM_CLAP)return -90;
    if(!opaque_alpha(image))return -97; // JPEG cannot retain alpha without changing gain-map math.
    std::vector<uint8_t> oriented;
    if(image->transformFlags & (AVIF_TRANSFORM_IROT|AVIF_TRANSFORM_IMIR)) {
        oriented=with_orientation(quality.exif,quality.exif_size,image_orientation(image));
        quality.exif=oriented.data();quality.exif_size=oriented.size();
    }
    uhdr_gainmap_metadata_t metadata{};
    if(!to_uhdr_metadata(image,metadata))return -85;
    std::vector<uint8_t> base,map;
    if(!jpeg_compress(image,quality.jpeg(),true,base))return -86;
    if(!insert_jpeg_exif(base,quality))return -87;
    if(!original_map && !jpeg_compress(image->gainMap->image,quality.jpeg_gain_map_quality(),false,map,image))return -86;
    Uhdr enc(uhdr_create_encoder(),uhdr_release_encoder);if(!enc)return -87;
    uhdr_compressed_image_t b{base.data(),base.size(),base.size(),gamut(image->colorPrimaries),UHDR_CT_SRGB,UHDR_CR_FULL_RANGE};
    uhdr_compressed_image_t g{original_map?const_cast<uint8_t*>(original_map):map.data(),original_map?original_map_size:map.size(),original_map?original_map_size:map.size(),gamut(image->gainMap->altColorPrimaries),UHDR_CT_LINEAR,UHDR_CR_FULL_RANGE};
    if(!ok(uhdr_enc_set_compressed_image(enc.get(),&b,UHDR_BASE_IMG)) || !ok(uhdr_enc_set_gainmap_image(enc.get(),&g,&metadata)))return -87;
    const auto status=uhdr_encode(enc.get());
    if(!ok(status)){std::fprintf(stderr,"Gain-map JPEG packaging failed: %s\n",status.has_detail?status.detail:"no codec detail");return -88;}
    const auto* bytes=uhdr_get_encoded_stream(enc.get());if(!bytes)return -88;
    return write_output_bytes(path,bytes->data,bytes->data_sz)?1:-83;
}
int write_source(avifImage* image,int target,const char* path,StillEncodeQuality quality,int* info,
                 const uint8_t* original_map=nullptr,size_t original_map_size=0,bool keep_exif=true) {
    if(!image)return -80;
    if(quality.remove_alpha) {
        if(!opaque_alpha(image))return -97; // Actual transparency needs linear compositing.
        avifImageFreePlanes(image,AVIF_PLANES_A);
    }
    const bool gain=image->gainMap && image->gainMap->image;
    if(gain && (target==3||target==kWebpSourceTarget))return -96;
    info[0]=image->width;info[1]=image->height;info[2]=gain && target!=1;info[3]=image->transferCharacteristics;
    if(gain && target!=1) {
        const auto oldW=image->gainMap->image->width,oldH=image->gainMap->image->height;
        if(!downsize_map(image,quality.jpeg_gain_map_scale()))return -89;
        if(oldW!=image->gainMap->image->width || oldH!=image->gainMap->image->height)original_map=nullptr;
    }
    const unsigned orient=(image->transformFlags&(AVIF_TRANSFORM_IROT|AVIF_TRANSFORM_IMIR))?
        image_orientation(image):orientation(quality.exif,quality.exif_size);
    if(orient>=5)std::swap(info[0],info[1]);
    if(target==0)return gain?write_gainmap_jpeg(image,path,quality,original_map,original_map_size):write_source_jpeg(image,path,quality);
    if(target==2) {
        // Equivalent ICCs can use CICP; custom ICCs remain intact in the ISO container.
        gain_map_cicp(image);
        const bool repair=quality.gain_map_reconstruction!=0;
        if(image->gainMap && ((repair&&image->gainMap->image->yuvFormat!=AVIF_PIXEL_FORMAT_YUV444)||
            (!quality.avif_lossless()&&image->gainMap->image->matrixCoefficients==AVIF_MATRIX_COEFFICIENTS_IDENTITY))) {
            auto* map=image->gainMap->image;Image packed(nullptr,avifImageDestroy);
            if(repair) {
                std::vector<float> codes;unsigned w=0,h=0;
                if(!decode_gain_map_f32(image->gainMap,codes,w,h))return -91;
                std::vector<uint16_t> rgb(size_t(w)*h*4,65535);
                for(size_t i=0;i<size_t(w)*h;++i)for(unsigned c=0;c<3;++c)rgb[i*4+c]=uint16_t(std::lround(codes[i*3+c]*65535.f));
                packed=from_rgb(w,h,rgb.data(),true,map->depth,2,2,quality,true);
            } else {
                std::vector<uint8_t> rgb;const bool sixteen=map->depth>8;
                if(!rgb_pixels(map,sixteen?16:8,rgb))return -91;
                packed=from_rgb(map->width,map->height,rgb.data(),sixteen,map->depth,2,2,quality,true);
            }
            if(!packed)return -91;
            image->gainMap->image=packed.release();avifImageDestroy(map);
        }
        // Other decoded AVIF planes remain unchanged; lossless identity planes
        // are only repacked when the requested AV1 encode is lossy.
        return write_avif_source(image,path,quality);
    }
    StillSourceColor color; color.bits=image->depth;color.primaries=image->colorPrimaries;
    color.transfer=image->transferCharacteristics;color.icc=image->icc.data;color.icc_size=image->icc.size;
    if((color.transfer==16 || color.transfer==18) && (color.primaries==1 || color.primaries==9 || color.primaries==12))color.icc_size=0;
    color.orientation=orientation(quality.exif,quality.exif_size);
    if(image->transformFlags & (AVIF_TRANSFORM_IROT|AVIF_TRANSFORM_IMIR|AVIF_TRANSFORM_CLAP)) {
        if(image->transformFlags & AVIF_TRANSFORM_CLAP)return -90;
        color.orientation=image_orientation(image);
    }
    const bool sixteen=image->depth>8;
    std::vector<uint8_t> rgb;
    if(!rgb_pixels(image,sixteen?16:8,rgb))return -91;
    if(target==3 || target==kWebpSourceTarget) {
        if(!keep_exif)quality.exif_size=0;
        if(color.primaries==0||color.primaries==2)color.primaries=1;
        if(color.transfer==0||color.transfer==2)color.transfer=13;
    }
    if(target==kWebpSourceTarget)return encode_webp_source(image->width,image->height,rgb.data(),sixteen,color,path,quality);
    if (target == 1) quality.release_input = [&rgb] { std::vector<uint8_t>().swap(rgb); };
    const int rc=target==3?encode_png_source(image->width,image->height,rgb.data(),sixteen,color,path,quality):
        encode_jxl_source(image->width,image->height,rgb.data(),sixteen,color,path,quality);
    return rc==0?1:rc;
}
} // namespace

std::unique_ptr<avifImage,decltype(&avifImageDestroy)> decode_jpeg_gain_map(const uint8_t* data,size_t size,unsigned max_edge) {
    Uhdr decoder(uhdr_create_decoder(),uhdr_release_decoder);
    if(!decoder)return Image(nullptr,avifImageDestroy);
    uhdr_compressed_image_t compressed{const_cast<uint8_t*>(data),size,size,UHDR_CG_UNSPECIFIED,UHDR_CT_UNSPECIFIED,UHDR_CR_FULL_RANGE};
    if(!ok(uhdr_dec_set_image(decoder.get(),&compressed))||!ok(uhdr_dec_probe(decoder.get())))return Image(nullptr,avifImageDestroy);
    const auto* base=uhdr_dec_get_base_image(decoder.get());const auto* map=uhdr_dec_get_gainmap_image(decoder.get());
    const auto* metadata=uhdr_dec_get_gainmap_metadata(decoder.get());
    if(!base||!map||!metadata)return Image(nullptr,avifImageDestroy);
    const StillEncodeQuality exact(0);std::vector<uint8_t> icc,exif,mapIcc;
    auto image=jpeg_image(base->data,base->data_sz,exact,false,&icc,&exif,max_edge);
    if(!image)return Image(nullptr,avifImageDestroy);
    // Gain sampling maps pixel centers between the decoded rendition sizes.
    const unsigned gain_edge=max_edge?std::max(image->width,image->height):0;
    uhdr_gainmap_metadata_t effective_meta{};bool remapped_apple=false;
    auto gain=decode_jpeg_map_image(map->data,map->data_sz,exif,*metadata,exact,gain_edge,&mapIcc,effective_meta,remapped_apple);
    if(!gain)return Image(nullptr,avifImageDestroy);
    if(!icc.empty()&&avifImageSetProfileICC(image.get(),icc.data(),icc.size())!=AVIF_RESULT_OK)return Image(nullptr,avifImageDestroy);
    if(!exif.empty()&&avifImageSetMetadataExif(image.get(),exif.data(),exif.size())!=AVIF_RESULT_OK)return Image(nullptr,avifImageDestroy);
    image->gainMap=avifGainMapCreate();if(!image->gainMap)return Image(nullptr,avifImageDestroy);
    image->gainMap->image=gain.release();
    if(!from_uhdr_metadata(effective_meta,image->gainMap,image->colorPrimaries))return Image(nullptr,avifImageDestroy);
    if(!mapIcc.empty()) {
        const uint8_t prefix[]={'I','C','C','_','P','R','O','F','I','L','E',0,1,1};
        std::vector<uint8_t> tagged(prefix,prefix+sizeof(prefix));tagged.insert(tagged.end(),mapIcc.begin(),mapIcc.end());
        const auto alternate=ultrahdr::IccHelper::readIccColorGamut(tagged.data(),tagged.size());
        if(alternate!=UHDR_CG_UNSPECIFIED)image->gainMap->altColorPrimaries=static_cast<avifColorPrimaries>(primary(alternate));
        else if(avifRWDataSet(&image->gainMap->altICC,mapIcc.data(),mapIcc.size())!=AVIF_RESULT_OK)return Image(nullptr,avifImageDestroy);
    }
    return image;
}

std::unique_ptr<avifImage,decltype(&avifImageDestroy)> decode_heif_avif(const uint8_t* data,size_t size,unsigned edge,const uint8_t** original_map,size_t* original_map_size,std::vector<float>* gain_codes) {
    if(gain_codes)gain_codes->clear();
    if(original_map)*original_map=nullptr;
    if(original_map_size)*original_map_size=0;
    if(edge==0) {
        if(auto native=decode_heif_avif_native(data,size,0,original_map,original_map_size,gain_codes)) {
            if(native->gainMap)gain_map_cicp(native.get());
            return native;
        }
    }
    auto source=decode_heif(data,size,edge,gain_codes!=nullptr);const auto& base=source.base;
    if(gain_codes)*gain_codes=std::move(source.gain_codes);
    if(original_map)*original_map=source.encoded_gain;
    if(original_map_size)*original_map_size=source.encoded_gain_size;
    // Pack the original integer RGB codes with identity/full range at their
    // native depth; output quality is applied only by the requested encoder.
    const StillEncodeQuality exact(0);
    auto image=from_rgb(base.width,base.height,base.pixels.data(),base.bits>8,base.bits,base.primaries,base.transfer,exact);
    if(!image)throw std::runtime_error("Cannot pack HEIC source pixels");
    std::vector<uint8_t>().swap(source.base.pixels);
    if(!base.icc.empty()&&avifImageSetProfileICC(image.get(),base.icc.data(),base.icc.size())!=AVIF_RESULT_OK)throw std::runtime_error("Cannot retain HEIC ICC");
    if(!base.exif.empty()&&avifImageSetMetadataExif(image.get(),base.exif.data(),base.exif.size())!=AVIF_RESULT_OK)throw std::runtime_error("Cannot retain HEIC EXIF");
    if(!source.gain.pixels.empty()||(source.gain.width&&source.gain.height)){
        const auto& gain=source.gain;
        Image map=!gain.pixels.empty()
            ? from_rgb(gain.width,gain.height,gain.pixels.data(),false,8,2,2,exact,true,true)
            : Image(avifImageCreate(gain.width,gain.height,8,AVIF_PIXEL_FORMAT_YUV400),avifImageDestroy);
        image->gainMap=avifGainMapCreate();if(!map||!image->gainMap)throw std::runtime_error("Cannot allocate HEIC gain map");
        image->gainMap->image=map.release();uhdr_gainmap_metadata_t metadata{};
        if(source.gain_metadata.has_values) {
            const auto& m=source.gain_metadata;
            for(unsigned c=0;c<3;++c){
                metadata.min_content_boost[c]=m.min_boost[c];
                metadata.max_content_boost[c]=m.max_boost[c];
                metadata.gamma[c]=m.gamma[c];
                metadata.offset_sdr[c]=m.offset_sdr[c];
                metadata.offset_hdr[c]=m.offset_hdr[c];
            }
            metadata.hdr_capacity_min=m.hdr_capacity_min;
            metadata.hdr_capacity_max=m.hdr_capacity_max;
            metadata.use_base_cg=m.use_base_cg?1:0;
        } else {
            for(unsigned c=0;c<3;++c){metadata.min_content_boost[c]=1;metadata.max_content_boost[c]=source.max_boost;metadata.gamma[c]=1;}
            metadata.hdr_capacity_min=1;metadata.hdr_capacity_max=source.display_ratio;metadata.use_base_cg=1;
        }
        if(!from_uhdr_metadata(metadata,image->gainMap,base.primaries))throw std::runtime_error("Cannot retain HEIC gain-map metadata");
        if(source.gain_metadata.has_values&&source.gain_metadata.base_is_hdr)
            std::swap(image->gainMap->baseHdrHeadroom,image->gainMap->alternateHdrHeadroom);
        gain_map_cicp(image.get());
    }
    return image;
}

// 0=not handled; 1=encoded; negative=real error, never silently discard a detected gain map.
int convert_source(const uint8_t* data, size_t size, int kind, int target,
                   const char* output, StillEncodeQuality quality, bool keep_exif, int* out_info) try {
    if (!data || !size || !output || !out_info) return -80;
    struct Path { const char* p; const char* get() const { return p; } } path{output};
    Image image(nullptr,avifImageDestroy);Decoder decoder(nullptr,avifDecoderDestroy);
    avifImage* decoded_image=nullptr;
    Uhdr jpeg(nullptr,uhdr_release_decoder);std::vector<uint8_t> exif,icc;
    const uint8_t* original_map=nullptr;size_t original_map_size=0;
    if(kind==1) {
        decoder.reset(avifDecoderCreate());if(!decoder)return -80;
        decoder->imageSizeLimit=kLimit;
        decoder->imageDimensionLimit=0;
        decoder->ignoreExif=AVIF_FALSE;decoder->ignoreXMP=AVIF_TRUE;
        decoder->imageContentToDecode=target==1?AVIF_IMAGE_CONTENT_DECODE_DEFAULT:AVIF_IMAGE_CONTENT_ALL;
        // Avoid libaom's row-parallel coefficient buffer spike during AV1 decode.
        decoder->maxThreads=1;
        if(avifDecoderSetIOMemory(decoder.get(),data,size)!=AVIF_RESULT_OK)return -92;
        auto parsed=avifDecoderParse(decoder.get());
        if(parsed!=AVIF_RESULT_OK) {decoder->ignoreExif=AVIF_TRUE;parsed=avifDecoderParse(decoder.get());}
        if(parsed!=AVIF_RESULT_OK)return -92;
        if(target==0 && !decoder->image->gainMap &&
           (decoder->image->transferCharacteristics==16 || decoder->image->transferCharacteristics==18))return 0;
        if(avifDecoderNextImage(decoder.get())!=AVIF_RESULT_OK)return -93;
        decoded_image=decoder->image;
        if(decoded_image->exif.size)exif.assign(decoded_image->exif.data,decoded_image->exif.data+decoded_image->exif.size);
        if (target == 2) {
            // Keep only the decoded planes while the AV1 encoder is running.
            image.reset(avifImageCreateEmpty());
            if (!image || avifImageCopy(image.get(), decoded_image, AVIF_PLANES_ALL) != AVIF_RESULT_OK) return -80;
            // libavif 1.4 omits the alternate range when copying a gain map.
            if (image->gainMap) image->gainMap->altYUVRange = decoded_image->gainMap->altYUVRange;
            decoded_image = nullptr;
            decoder.reset();
        }
    } else if(kind==0) {
        jpeg.reset(uhdr_create_decoder());if(!jpeg)return -80;
        uhdr_compressed_image_t source{const_cast<uint8_t*>(data),size_t(size),size_t(size),UHDR_CG_UNSPECIFIED,UHDR_CT_UNSPECIFIED,UHDR_CR_FULL_RANGE};
        const bool gain=ok(uhdr_dec_set_image(jpeg.get(),&source)) && ok(uhdr_dec_probe(jpeg.get()));
        const auto* base=gain?uhdr_dec_get_base_image(jpeg.get()):nullptr;
        if(target==1 || target==3 || target==kWebpSourceTarget || (target==0&&!gain)) {
            int info[5]{};
            const int rc=jpeg_to_integer(base?base->data:data,base?base->data_sz:size,target,path.get(),quality,keep_exif,info);
            std::copy(info,info+5,out_info);return rc;
        }
        image=jpeg_image(base?base->data:data,base?base->data_sz:size,quality,false,&icc,&exif);
        if(!image)return -94;
        if(!icc.empty() && avifImageSetProfileICC(image.get(),icc.data(),icc.size())!=AVIF_RESULT_OK)return -80;
        if(gain && target!=1) {
            const auto* map=uhdr_dec_get_gainmap_image(jpeg.get());const auto* metadata=uhdr_dec_get_gainmap_metadata(jpeg.get());
            if(!map||!metadata)return -95;
            std::vector<uint8_t> gain_icc;uhdr_gainmap_metadata_t effective_meta{};bool remapped_apple=false;
            auto gain_image=decode_jpeg_map_image(map->data,map->data_sz,exif,*metadata,quality,0,&gain_icc,effective_meta,remapped_apple);
            image->gainMap=avifGainMapCreate();if(!gain_image||!image->gainMap)return -95;
            image->gainMap->image=gain_image.release();
            if(!from_uhdr_metadata(effective_meta,image->gainMap,image->colorPrimaries))return -95;
            if(!gain_icc.empty()) {
                const uint8_t prefix[]={'I','C','C','_','P','R','O','F','I','L','E',0,1,1};
                std::vector<uint8_t> tagged(prefix,prefix+sizeof(prefix));tagged.insert(tagged.end(),gain_icc.begin(),gain_icc.end());
                const auto alternate=ultrahdr::IccHelper::readIccColorGamut(tagged.data(),tagged.size());
                if(alternate!=UHDR_CG_UNSPECIFIED)image->gainMap->altColorPrimaries=static_cast<avifColorPrimaries>(primary(alternate));
                else if(avifRWDataSet(&image->gainMap->altICC,gain_icc.data(),gain_icc.size())!=AVIF_RESULT_OK)return -95;
            }
            if(!remapped_apple){original_map=static_cast<const uint8_t*>(map->data);original_map_size=map->data_sz;}
        }
    } else if(kind==7) {
        image=decode_heif_avif(data,size,0,&original_map,&original_map_size);
        if(image->exif.size)exif.assign(image->exif.data,image->exif.data+image->exif.size);
    } else if(kind==3) {
        bool unsupported=false;
        int encoded=0;int info[5]{};
        image=jxl_image(data,size,target,quality,keep_exif,icc,exif,unsupported,path.get(),encoded,info);
        if(encoded){std::copy(info,info+5,out_info);return encoded;}
        if(unsupported)return 0;
        if(!image)return -94;
    } else return 0;
    avifImage* source_image=decoded_image?decoded_image:image.get();
    if((target==1||target==3||target==kWebpSourceTarget)&&source_image->gainMap&&quality.gain_map_reconstruction!=2) {
        // These SDR/source formats cannot carry an ISO gain map. Off/Auto
        // deliberately export the stored base; Full uses the F32 render path.
        avifGainMapDestroy(source_image->gainMap);source_image->gainMap=nullptr;
    }
    const auto source_format=source_image->yuvFormat;
    const auto format=source_format==AVIF_PIXEL_FORMAT_YUV400?source_format:
        avif_pixel_format(quality.avif_chroma,source_format);
    const bool change_format=source_format!=format;
    const bool repack_identity=kind==7||(!quality.avif_lossless()&&source_image->matrixCoefficients==AVIF_MATRIX_COEFFICIENTS_IDENTITY);
    if(target==2&&(repack_identity||change_format)) {
        // HEIF uses identity RGB packing internally. Change that matrix before
        // lossy encoding, and resample decoded AVIF when explicitly requested.
        gain_map_cicp(source_image);
        if(!quality.avif_lossless()||change_format) {
            std::vector<uint8_t> rgb;const bool sixteen=source_image->depth>8;
            if(!rgb_pixels(source_image,sixteen?16:8,rgb))return -91;
            avifImageFreePlanes(source_image,AVIF_PLANES_ALL);
            if(kind==7)source_image->depth=avif_source_depth(source_image->depth,quality);
            if(repack_identity&&!quality.avif_lossless())
                source_image->matrixCoefficients=source_image->colorPrimaries==9?AVIF_MATRIX_COEFFICIENTS_BT2020_NCL:AVIF_MATRIX_COEFFICIENTS_BT709;
            source_image->yuvFormat=format;
            if(change_format)source_image->yuvChromaSamplePosition=AVIF_CHROMA_SAMPLE_POSITION_UNKNOWN;
            avifRGBImage packed;avifRGBImageSetDefaults(&packed,source_image);packed.format=AVIF_RGB_FORMAT_RGBA;
            packed.depth=sixteen?16:8;packed.pixels=rgb.data();packed.rowBytes=source_image->width*4*(sixteen?2:1);
            if(avifImageRGBToYUV(source_image,&packed)!=AVIF_RESULT_OK)return -91;
        }
        if(kind==7&&source_image->gainMap) {
            source_image->gainMap->altDepth=std::max(10u,source_image->depth);
            source_image->gainMap->altMatrixCoefficients=source_image->matrixCoefficients;
        }
    }
    const unsigned orient=orientation(exif.data(),exif.size());
    if(!keep_exif)exif=orientation_exif(orient);
    quality.exif=exif.data();quality.exif_size=exif.size();
    // AVIF's stored transforms are authoritative; applying EXIF to an already transformed
    // source would overwrite them. Keep the source metadata directly in that case.
    if(target==2&&(kind==7||(kind==1&&(orient==1||
       (source_image->transformFlags&(AVIF_TRANSFORM_IROT|AVIF_TRANSFORM_IMIR)))))) {
        if(!keep_exif)avifRWDataFree(&source_image->exif);
        quality.exif=nullptr;quality.exif_size=0;
    }
    int info[5]{};const int result=write_source(source_image,target,path.get(),quality,info,original_map,original_map_size,keep_exif);
    std::copy(info,info+5,out_info);return result;
} catch(const std::exception& error) {std::fprintf(stderr,"Source conversion failed: %s\n",error.what());return -99;}
catch(...) {return -99;}


int source_orientation(const uint8_t* data,size_t size,int kind,std::vector<uint8_t>* exif) {
    if(kind==0) {
        const auto image=decode_jpeg(data,size,true);
        const unsigned orient=image.orientation;
        if(exif)*exif=with_orientation(image.exif.data(),image.exif.size(),1);
        return orient;
    }
    if(kind==1) {
        Decoder dec(avifDecoderCreate(),avifDecoderDestroy);if(!dec)return -1;
        dec->imageSizeLimit=kLimit;dec->imageDimensionLimit=0;
        dec->ignoreExif=AVIF_FALSE;
        if(avifDecoderSetIOMemory(dec.get(),data,size)!=AVIF_RESULT_OK||avifDecoderParse(dec.get())!=AVIF_RESULT_OK)return -1;
        if(dec->image->transformFlags&AVIF_TRANSFORM_CLAP)return -1;
        return dec->image->transformFlags&(AVIF_TRANSFORM_IROT|AVIF_TRANSFORM_IMIR)?image_orientation(dec->image):orientation(dec->image->exif.data,dec->image->exif.size);
    }
    return 1;
}
void normalize_exif(std::vector<uint8_t>& exif) {
    if(!exif.empty())exif=with_orientation(exif.data(),exif.size(),1);
}
std::vector<uint8_t> source_jpeg_icc(const uint8_t* data,size_t size) { return jpeg_icc(data,size); }

int convert_regular_source(const RegularImage& raster, int target, const char* path,
                           StillEncodeQuality quality, bool keep_exif, int* info) {
    if(!raster.floating_pixels.empty())return 0; // Float HDR needs the shared F32 processing path.
    if(quality.remove_alpha&&!raster.cmyk&&raster.channels==4&&!opaque_rgba(raster.pixels.data(),size_t(raster.width)*raster.height,raster.bits))return -97;
    std::vector<uint8_t> exif=keep_exif?raster.exif:std::vector<uint8_t>{};
    if(exif.empty())exif=orientation_exif(raster.orientation);
    quality.exif=exif.data();quality.exif_size=exif.size();
    info[0]=raster.width;info[1]=raster.height;info[2]=0;info[3]=raster.transfer;
    if(target==3 || target==kWebpSourceTarget) {
        StillSourceColor color;color.bits=raster.bits;color.orientation=raster.orientation;
        color.channels=raster.channels;color.cmyk=raster.cmyk;color.gray=raster.gray;
        color.primaries=raster.primaries;color.transfer=raster.transfer;
        color.icc=raster.icc.data();color.icc_size=raster.icc.size();
        if(!keep_exif)quality.exif_size=0;
        if(color.orientation>=5)std::swap(info[0],info[1]);
        if(target==kWebpSourceTarget)
            return encode_webp_source(raster.width,raster.height,raster.pixels.data(),raster.bits>8,color,path,quality);
        const int rc=encode_png_source(raster.width,raster.height,raster.pixels.data(),raster.bits>8,color,path,quality);
        return rc==0?1:rc;
    }
    if(target==1) {
        if(raster.orientation>=5)std::swap(info[0],info[1]);
        StillSourceColor color;color.bits=raster.bits;color.orientation=raster.orientation;
        color.channels=raster.channels;color.cmyk=raster.cmyk;color.gray=raster.gray;
        color.primaries=raster.primaries;color.transfer=raster.transfer;
        color.icc=raster.icc.data();color.icc_size=raster.icc.size();
        const int rc=encode_jxl_source(raster.width,raster.height,raster.pixels.data(),raster.bits>8,color,path,quality);
        return rc==0?1:rc;
    }
    if(target==0) {
        if(raster.orientation>=5)std::swap(info[0],info[1]);
        StillSourceColor color;color.bits=raster.bits;color.orientation=raster.orientation;
        color.channels=raster.channels;color.cmyk=raster.cmyk;color.gray=raster.gray;
        color.primaries=raster.primaries;color.transfer=raster.transfer;
        color.icc=raster.icc.data();color.icc_size=raster.icc.size();
        return write_rgb_jpeg(raster.width,raster.height,raster.pixels.data(),color,path,quality);
    }
    // AVIF cannot retain all 16-bit codes: use the explicitly selected 10/12-bit depth.
    auto image=from_rgb(raster.width,raster.height,raster.pixels.data(),raster.bits>8,
        avif_source_depth(raster.bits,quality),raster.icc.empty()?raster.primaries:2,raster.icc.empty()?raster.transfer:2,quality,false,raster.gray||(raster.icc.size()>=20 && !std::memcmp(raster.icc.data()+16,"GRAY",4)));
    if(!image)return -94;
    if(!raster.icc.empty() && avifImageSetProfileICC(image.get(),raster.icc.data(),raster.icc.size())!=AVIF_RESULT_OK)return -80;
    return write_source(image.get(),target,path,quality,info);
}

namespace {
bool reconstruct_jxl_jpeg_bytes(const uint8_t* data, size_t size, std::vector<uint8_t>& out) {
    out.clear();
    auto dec = JxlDecoderMake(nullptr);
    if (!dec || JxlDecoderSubscribeEvents(dec.get(), JXL_DEC_JPEG_RECONSTRUCTION | JXL_DEC_FULL_IMAGE) != JXL_DEC_SUCCESS)
        return false;
    JxlDecoderSetInput(dec.get(), data, size);
    JxlDecoderCloseInput(dec.get());
    bool reconstructing = false;
    for (;;) {
        const auto status = JxlDecoderProcessInput(dec.get());
        if (status == JXL_DEC_JPEG_RECONSTRUCTION) {
            out.resize(std::max<size_t>(size, 65536u));
            if (JxlDecoderSetJPEGBuffer(dec.get(), out.data(), out.size()) != JXL_DEC_SUCCESS) {
                out.clear();
                return false;
            }
            reconstructing = true;
        } else if (status == JXL_DEC_JPEG_NEED_MORE_OUTPUT && reconstructing) {
            const size_t used = out.size() - JxlDecoderReleaseJPEGBuffer(dec.get());
            if (out.size() >= 512u * 1024u * 1024u) {
                out.clear();
                return false;
            }
            const size_t next_size = std::min<size_t>(out.size() * 2u, 512u * 1024u * 1024u);
            out.resize(next_size);
            if (JxlDecoderSetJPEGBuffer(dec.get(), out.data() + used, out.size() - used) != JXL_DEC_SUCCESS) {
                out.clear();
                return false;
            }
        } else if (status == JXL_DEC_FULL_IMAGE || status == JXL_DEC_SUCCESS) {
            if (!reconstructing) {
                out.clear();
                return false;
            }
            const size_t remaining = JxlDecoderReleaseJPEGBuffer(dec.get());
            out.resize(out.size() - remaining);
            return !out.empty();
        } else {
            // Includes JXL_DEC_NEED_IMAGE_OUT_BUFFER (no jbrd present), errors, EOF.
            out.clear();
            return false;
        }
    }
}

int jpeg_bytes_primary(const uint8_t* data, size_t size) {
    const auto icc = jpeg_icc(data, size);
    if (icc.empty()) return 1;
    const uint8_t prefix[] = {'I','C','C','_','P','R','O','F','I','L','E',0,1,1};
    std::vector<uint8_t> tagged(prefix, prefix + sizeof(prefix));
    tagged.insert(tagged.end(), icc.begin(), icc.end());
    const auto cg = ultrahdr::IccHelper::readIccColorGamut(tagged.data(), tagged.size());
    return primary(cg);
}
} // namespace

int transcode_jpeg_gain_map(const uint8_t* data, size_t size, const char* path, bool keep_exif,
                            int effort, bool progressive, int* out_info,
                            bool progressive_dc, bool progressive_ac, bool fallback) try {
    if (!data || !size || !path || !out_info) return -80;
    Uhdr decoder(uhdr_create_decoder(), uhdr_release_decoder);
    if (!decoder) return -80;
    uhdr_compressed_image_t compressed{const_cast<uint8_t*>(data), size, size,
                                       UHDR_CG_UNSPECIFIED, UHDR_CT_UNSPECIFIED, UHDR_CR_FULL_RANGE};
    if (!ok(uhdr_dec_set_image(decoder.get(), &compressed)) || !ok(uhdr_dec_probe(decoder.get())))
        return -95;
    const auto* base = uhdr_dec_get_base_image(decoder.get());
    const auto* map = uhdr_dec_get_gainmap_image(decoder.get());
    const auto* metadata = uhdr_dec_get_gainmap_metadata(decoder.get());
    if (!base || !map || !metadata || !base->data || !base->data_sz || !map->data || !map->data_sz)
        return -95;

    const auto base_info = decode_jpeg(static_cast<const uint8_t*>(base->data), base->data_sz, true);
    if (base_info.cmyk) return -94;
    const int base_p = jpeg_bytes_primary(static_cast<const uint8_t*>(base->data), base->data_sz);

    auto map_raster = decode_jpeg(static_cast<const uint8_t*>(map->data), map->data_sz, false, false, 0);
    if (map_raster.pixels.empty() || !map_raster.width || !map_raster.height) return -95;

    uhdr_gainmap_metadata_t effective_meta = *metadata;
    if (is_apple_gainmap_jpeg(map->data, map->data_sz)) {
        float boost = 0.f;
        try {
            boost = apple_gainmap_headroom(base_info.exif);
        } catch (...) {
            boost = 0.f;
        }
        if (!std::isfinite(boost) || boost <= 1.f) {
            boost = std::isfinite(metadata->hdr_capacity_max) ? std::max(1.f, metadata->hdr_capacity_max) : 1.f;
        }
        if (boost > 1.f) {
            const double log_boost = std::log(double(boost));
            uint8_t lut[256];
            for (unsigned i = 0; i < 256; ++i) {
                const double linear = std::pow(i / 255.0, 2.2);
                const double code = std::log1p((double(boost) - 1.0) * linear) / log_boost;
                lut[i] = uint8_t(std::lround(std::clamp(code, 0.0, 1.0) * 255.0));
            }
            const size_t count = size_t(map_raster.width) * map_raster.height;
            for (size_t i = 0; i < count; ++i) {
                for (unsigned c = 0; c < 3; ++c) {
                    map_raster.pixels[i * 4 + c] = lut[map_raster.pixels[i * 4 + c]];
                }
            }
        }
        effective_meta = {};
        for (unsigned c = 0; c < 3; ++c) {
            effective_meta.min_content_boost[c] = 1.f;
            effective_meta.max_content_boost[c] = boost;
            effective_meta.gamma[c] = 1.f;
        }
        effective_meta.hdr_capacity_min = 1.f;
        effective_meta.hdr_capacity_max = boost;
        effective_meta.use_base_cg = 1;
    }

    const bool gray = map_raster.gray ||
        (map_raster.icc.size() >= 20 && !std::memcmp(map_raster.icc.data() + 16, "GRAY", 4));
    const unsigned channels = gray ? 1u : 3u;
    const size_t map_pixels = size_t(map_raster.width) * map_raster.height;
    std::vector<uint8_t> compact(map_pixels * channels);
    if (gray) {
        for (size_t i = 0; i < map_pixels; ++i) compact[i] = map_raster.pixels[i * 4];
    } else {
        for (size_t i = 0; i < map_pixels; ++i) {
            compact[i * 3 + 0] = map_raster.pixels[i * 4 + 0];
            compact[i * 3 + 1] = map_raster.pixels[i * 4 + 1];
            compact[i * 3 + 2] = map_raster.pixels[i * 4 + 2];
        }
    }

    std::unique_ptr<avifGainMap, decltype(&avifGainMapDestroy)> gm(avifGainMapCreate(), avifGainMapDestroy);
    if (!gm || !from_uhdr_metadata(effective_meta, gm.get(), base_p)) return -95;
    if (!map_raster.icc.empty()) {
        const uint8_t prefix[] = {'I','C','C','_','P','R','O','F','I','L','E',0,1,1};
        std::vector<uint8_t> tagged(prefix, prefix + sizeof(prefix));
        tagged.insert(tagged.end(), map_raster.icc.begin(), map_raster.icc.end());
        const auto alternate = ultrahdr::IccHelper::readIccColorGamut(tagged.data(), tagged.size());
        if (alternate != UHDR_CG_UNSPECIFIED) gm->altColorPrimaries = static_cast<avifColorPrimaries>(primary(alternate));
        else if (avifRWDataSet(&gm->altICC, map_raster.icc.data(), map_raster.icc.size()) != AVIF_RESULT_OK) return -95;
    }
    std::vector<uint8_t>().swap(map_raster.pixels);

    std::vector<uint8_t> jhgm_box;
    int rc = build_jxl_gain_map_box_lossless(gm.get(), compact.data(),
        map_raster.width, map_raster.height, channels, gray, base_p, effort, jhgm_box);
    if (rc != 0) return rc;
    std::vector<uint8_t>().swap(compact);
    gm.reset();

    // libjxl stores bytes after the base JPEG EOI in standard jbrd tail_data (max 4,260,096 B).
    // Passing the full input JPEG preserves the original gain map JPEG (including MPF / Apple HDR)
    // byte-for-byte in standard jbrd without any custom box, while keeping -d 0 modular jhgm.
    constexpr size_t kJxlMaxJbrdTailData = 4260096u;
    const bool keep_tail = size > base->data_sz && (size - base->data_sz) <= kJxlMaxJbrdTailData;
    const uint8_t* jpeg_ptr = keep_tail ? data : static_cast<const uint8_t*>(base->data);
    const size_t jpeg_size = keep_tail ? size : base->data_sz;
    if (keep_tail) decoder.reset();
    rc = transcode_jpeg(jpeg_ptr, jpeg_size,
                        path, keep_exif, effort, progressive, &jhgm_box,
                        progressive_dc, progressive_ac, fallback);
    if (rc != 0) return rc;

    out_info[0] = base_info.width;
    out_info[1] = base_info.height;
    if (base_info.orientation >= 5) std::swap(out_info[0], out_info[1]);
    out_info[2] = 1;
    out_info[3] = 13;
    return 1;
} catch (const std::exception& error) {
    std::fprintf(stderr, "JPEG gain-map transcoding failed: %s\n", error.what());
    return -99;
} catch (...) {
    return -99;
}

namespace {

bool strip_jpeg_exif_bytes(const uint8_t* data, size_t size, unsigned keep_orientation,
                           std::vector<uint8_t>& out) {
    if (!data || size < 4 || data[0] != 0xFF || data[1] != 0xD8) return false;
    struct Range { size_t start, end; };
    std::vector<Range> exif_ranges;
    size_t mpf_payload = 0, mpf_payload_len = 0;
    size_t pos = 2;
    while (pos + 2 <= size) {
        const size_t marker_start = pos;
        if (data[pos] != 0xFF) break;
        while (pos < size && data[pos] == 0xFF) ++pos;
        if (pos >= size) break;
        const uint8_t marker = data[pos++];
        if (marker == 0xDA || marker == 0xD9) break; // SOS / EOI
        if (marker == 0x01 || (marker >= 0xD0 && marker <= 0xD7)) continue;
        if (pos + 2 > size) break;
        const size_t seg_len = (size_t(data[pos]) << 8) | size_t(data[pos + 1]);
        if (seg_len < 2 || seg_len > size - pos) break;
        const size_t seg_end = pos + seg_len;
        const uint8_t* payload = data + pos + 2;
        const size_t payload_len = seg_len - 2;
        if (marker == 0xE1 && payload_len >= 6 && std::memcmp(payload, "Exif\0\0", 6) == 0) {
            exif_ranges.push_back({marker_start, seg_end});
        } else if (marker == 0xE2 && payload_len >= 12 && std::memcmp(payload, "MPF\0", 4) == 0) {
            mpf_payload = pos + 2;
            mpf_payload_len = payload_len;
        }
        pos = seg_end;
    }
    if (exif_ranges.empty()) return false;

    std::vector<uint8_t> replacement;
    if (keep_orientation >= 2 && keep_orientation <= 8) {
        auto minimal = orientation_exif(keep_orientation);
        const size_t app1_len = 2 + 6 + minimal.size();
        replacement.reserve(2 + app1_len);
        replacement.push_back(0xFF);
        replacement.push_back(0xE1);
        replacement.push_back(uint8_t((app1_len >> 8) & 0xFF));
        replacement.push_back(uint8_t(app1_len & 0xFF));
        const uint8_t header[6] = {'E', 'x', 'i', 'f', 0, 0};
        replacement.insert(replacement.end(), header, header + 6);
        replacement.insert(replacement.end(), minimal.begin(), minimal.end());
    }

    size_t total_removed = 0;
    size_t removed_after_mpf = 0;
    size_t mpf_shift_before = 0;
    for (const auto& r : exif_ranges) {
        const size_t len = r.end - r.start;
        total_removed += len;
        if (mpf_payload) {
            if (r.end <= mpf_payload) mpf_shift_before += len;
            else if (r.start >= mpf_payload + mpf_payload_len) removed_after_mpf += len;
        }
    }

    out.clear();
    out.reserve(size - total_removed + replacement.size());
    out.push_back(0xFF);
    out.push_back(0xD8);
    out.insert(out.end(), replacement.begin(), replacement.end());
    size_t cursor = 2;
    for (const auto& r : exif_ranges) {
        if (r.start > cursor) out.insert(out.end(), data + cursor, data + r.start);
        cursor = r.end;
    }
    if (cursor < size) out.insert(out.end(), data + cursor, data + size);

    // Adjust MPF primary image size and secondary image offsets if present.
    if (mpf_payload && (total_removed != replacement.size() || removed_after_mpf)) {
        const ptrdiff_t total_delta = ptrdiff_t(replacement.size()) - ptrdiff_t(total_removed);
        const size_t new_mpf = mpf_payload + replacement.size() - mpf_shift_before;
        if (new_mpf + 12 <= out.size() && std::memcmp(out.data() + new_mpf, "MPF\0", 4) == 0) {
            const size_t tiff = new_mpf + 4;
            const size_t tiff_len = mpf_payload_len - 4;
            const bool le = std::memcmp(out.data() + tiff, "II*\0", 4) == 0;
            const bool be = std::memcmp(out.data() + tiff, "MM\0*", 4) == 0;
            if (le || be) {
                auto u16 = [&](size_t off) -> uint16_t {
                    return le ? uint16_t(out[tiff + off] | (out[tiff + off + 1] << 8))
                              : uint16_t((out[tiff + off] << 8) | out[tiff + off + 1]);
                };
                auto u32 = [&](size_t off) -> uint32_t {
                    return le ? uint32_t(out[tiff + off]) | (uint32_t(out[tiff + off + 1]) << 8) |
                                (uint32_t(out[tiff + off + 2]) << 16) | (uint32_t(out[tiff + off + 3]) << 24)
                              : (uint32_t(out[tiff + off]) << 24) | (uint32_t(out[tiff + off + 1]) << 16) |
                                (uint32_t(out[tiff + off + 2]) << 8) | uint32_t(out[tiff + off + 3]);
                };
                auto w32 = [&](size_t off, uint32_t v) {
                    if (le) {
                        out[tiff + off + 0] = uint8_t(v & 0xFF);
                        out[tiff + off + 1] = uint8_t((v >> 8) & 0xFF);
                        out[tiff + off + 2] = uint8_t((v >> 16) & 0xFF);
                        out[tiff + off + 3] = uint8_t((v >> 24) & 0xFF);
                    } else {
                        out[tiff + off + 0] = uint8_t((v >> 24) & 0xFF);
                        out[tiff + off + 1] = uint8_t((v >> 16) & 0xFF);
                        out[tiff + off + 2] = uint8_t((v >> 8) & 0xFF);
                        out[tiff + off + 3] = uint8_t(v & 0xFF);
                    }
                };
                const uint32_t ifd = u32(4);
                if (ifd >= 8 && ifd + 2 <= tiff_len) {
                    const uint16_t count = u16(ifd);
                    uint32_t num_images = 0;
                    uint32_t entry_off = 0, entry_bytes = 0;
                    for (uint16_t i = 0; i < count; ++i) {
                        const size_t e = ifd + 2 + size_t(i) * 12;
                        if (e + 12 > tiff_len) break;
                        const uint16_t tag = u16(e);
                        if (tag == 0xB001) num_images = u32(e + 8);
                        else if (tag == 0xB002) { entry_bytes = u32(e + 4); entry_off = u32(e + 8); }
                    }
                    if (num_images && entry_off >= 8 && entry_bytes >= num_images * 16 &&
                        size_t(entry_off) + size_t(num_images) * 16 <= tiff_len) {
                        for (uint32_t i = 0; i < num_images; ++i) {
                            const size_t mp = size_t(entry_off) + size_t(i) * 16;
                            if (i == 0) {
                                const uint32_t img_size = u32(mp + 4);
                                if (img_size && ptrdiff_t(img_size) + total_delta > 0) {
                                    w32(mp + 4, uint32_t(ptrdiff_t(img_size) + total_delta));
                                }
                            } else {
                                const uint32_t img_off = u32(mp + 8);
                                if (img_off && img_off > removed_after_mpf) {
                                    w32(mp + 8, uint32_t(img_off - removed_after_mpf));
                                }
                            }
                        }
                    }
                }
            }
        }
    }
    return true;
}

} // namespace

int reconstruct_jxl_to_jpeg(const uint8_t* data, size_t size, const char* path,
                            StillEncodeQuality quality, bool keep_exif, int* out_info) try {
    if (!data || !size || !path || !out_info) return -80;
    std::vector<uint8_t> base_jpeg;
    if (!reconstruct_jxl_jpeg_bytes(data, size, base_jpeg)) return -100;

    const auto base_info = decode_jpeg(base_jpeg.data(), base_jpeg.size(), true);
    if (!keep_exif && !base_info.exif.empty()) {
        std::vector<uint8_t> stripped;
        if (strip_jpeg_exif_bytes(base_jpeg.data(), base_jpeg.size(), base_info.orientation, stripped)) {
            base_jpeg.swap(stripped);
        }
    }
    out_info[0] = base_info.width;
    out_info[1] = base_info.height;
    if (base_info.orientation >= 5) std::swap(out_info[0], out_info[1]);
    out_info[2] = 0;
    out_info[3] = 13;

    // If standard jbrd tail_data already carries the original gain-map JPEG (MPF), write it verbatim.
    if (is_uhdr_image(base_jpeg.data(), static_cast<int>(base_jpeg.size())) == 1) {
        out_info[2] = 1;
        return write_output_bytes(path, base_jpeg.data(), base_jpeg.size()) ? 1 : -83;
    }

    if (!has_jxl_gain_map(data, size)) {
        return write_output_bytes(path, base_jpeg.data(), base_jpeg.size()) ? 1 : -83;
    }

    const int base_p = jpeg_bytes_primary(base_jpeg.data(), base_jpeg.size());
    Image owner(avifImageCreateEmpty(), avifImageDestroy);
    if (!owner) return -80;
    owner->colorPrimaries = static_cast<avifColorPrimaries>(base_p);
    owner->transferCharacteristics = AVIF_TRANSFER_CHARACTERISTICS_SRGB;
    const auto base_icc = jpeg_icc(base_jpeg.data(), base_jpeg.size());
    if (!base_icc.empty() && avifImageSetProfileICC(owner.get(), base_icc.data(), base_icc.size()) != AVIF_RESULT_OK)
        return -80;
    auto* gm = avifGainMapCreate();
    if (!gm) return -80;
    owner->gainMap = gm;

    std::vector<float> gain_codes;
    unsigned gw = 0, gh = 0, gain_bits = 0;
    bool gain_gray = false;
    if (!decode_jxl_gain_map_for_export(data, size, gm, gain_codes, gw, gh, gain_bits, gain_gray, base_p))
        return -95;

    const size_t map_pixels = size_t(gw) * gh;
    std::vector<uint8_t> gain_rgba(map_pixels * 4);
    for (size_t i = 0; i < map_pixels; ++i) {
        gain_rgba[i * 4 + 0] = static_cast<uint8_t>(std::lround(std::clamp(gain_codes[i * 3 + 0], 0.f, 1.f) * 255.f));
        gain_rgba[i * 4 + 1] = static_cast<uint8_t>(std::lround(std::clamp(gain_codes[i * 3 + 1], 0.f, 1.f) * 255.f));
        gain_rgba[i * 4 + 2] = static_cast<uint8_t>(std::lround(std::clamp(gain_codes[i * 3 + 2], 0.f, 1.f) * 255.f));
        gain_rgba[i * 4 + 3] = 255u;
    }
    auto map = from_rgb(gw, gh, gain_rgba.data(), false, 8, 2, 2, quality, true, gain_gray);
    if (!map) return -95;
    gm->image = map.release();

    uhdr_gainmap_metadata_t metadata{};
    if (!to_uhdr_metadata(owner.get(), metadata)) return -85;
    std::vector<uint8_t> map_jpeg;
    if (!jpeg_compress(gm->image, quality.jpeg_gain_map_quality(), false, map_jpeg, owner.get())) return -86;

    Uhdr enc(uhdr_create_encoder(), uhdr_release_encoder);
    if (!enc) return -87;
    uhdr_compressed_image_t b{base_jpeg.data(), base_jpeg.size(), base_jpeg.size(),
                              gamut(base_p), UHDR_CT_SRGB, UHDR_CR_FULL_RANGE};
    uhdr_compressed_image_t g{map_jpeg.data(), map_jpeg.size(), map_jpeg.size(),
                              gamut(gm->altColorPrimaries), UHDR_CT_LINEAR, UHDR_CR_FULL_RANGE};
    if (!ok(uhdr_enc_set_compressed_image(enc.get(), &b, UHDR_BASE_IMG)) ||
        !ok(uhdr_enc_set_gainmap_image(enc.get(), &g, &metadata)))
        return -87;
    const auto status = uhdr_encode(enc.get());
    if (!ok(status)) {
        std::fprintf(stderr, "Gain-map JPEG reconstruction failed: %s\n",
                     status.has_detail ? status.detail : "no codec detail");
        return -88;
    }
    const auto* bytes = uhdr_get_encoded_stream(enc.get());
    if (!bytes) return -88;
    out_info[2] = 1;
    return write_output_bytes(path, bytes->data, bytes->data_sz) ? 1 : -83;
} catch (const std::exception& error) {
    std::fprintf(stderr, "JXL to JPEG reconstruction failed: %s\n", error.what());
    return -99;
} catch (...) {
    return -99;
}
