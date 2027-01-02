#include "native/image_orientation.h"
#include "native/image_size.h"
#include "native/area_filter.h"
#include "native/animation.h"
#include "native/animation_decode.h"
#include "jxrc/converter.hpp"
#include "jxrc/version.hpp"
#include "reader_pixels.h"
#include "codec_api.h"
#include "render_analysis.h"
#include "native/sdr_mapping.h"
#include "native/output_color.h"
#include "native/output_file.h"
#include "native/avif_chroma.h"
#include "native/staged_output.h"
#include "working_pixels.h"
#include "input_format.h"
#include "heif_decode.h"
#include "gain_map.h"
#include "regular_decode.h"
#include "exif_metadata.h"
#include "hdr_parallel.h"
#include "linear_color_profile.h"
#include "skcms.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <fstream>
#include <limits>
#include <memory>
#include <optional>
#include <tuple>
#include <stdexcept>

// Ported RAW packing consults a per-call capture flag for its paired SDR render.
namespace { thread_local bool paired_sdr = false; }
bool export_pixels_keep_sdr() { return paired_sdr; }
bool export_pixels_capture() { return true; }
bool retain_reader_pixels(std::vector<uint8_t>&) { return false; }
bool retain_reader_pixels(std::vector<uint16_t>&) { return false; }
namespace jxrc {
namespace {
void require(bool condition,const std::string& message) { if(!condition) throw std::runtime_error(message); }
void range(double value,double low,double high,const char* name) {
    if(!std::isfinite(value)||value<low||value>high) throw std::invalid_argument(std::string(name)+" out of range");
}
bool linear_jxl(Target t) {return t==Target::jxl_linear||t==Target::jxl_scrgb;}
bool hlg_target(Target t) {return t==Target::png_hlg||t==Target::jxl_hlg||t==Target::avif_hlg;}
bool gain_target(Target t) {return t==Target::jpeg_gainmap||t==Target::avif_gainmap||t==Target::jxl_gainmap;}
bool hdr_target(Target t) {return gain_target(t)||linear_jxl(t)||output_color::display_hdr(t);}
std::vector<uint8_t> read(const std::filesystem::path& path,const std::function<bool()>& cancelled={},size_t limit=512u*1024*1024) {
    if(cancelled&&cancelled())throw std::runtime_error("Image read cancelled");
    std::ifstream f(path,std::ios::binary|std::ios::ate);
    require(bool(f),"Cannot open input: "+path.u8string());
    const auto n=f.tellg();require(n>0&&n<=512LL*1024*1024,"Input must be 1 byte to 512 MiB");
    if(static_cast<size_t>(n)>limit)return {};
    std::vector<uint8_t> bytes(static_cast<size_t>(n));f.seekg(0);
    for(size_t offset=0;offset<bytes.size();) {
        if(cancelled&&cancelled())throw std::runtime_error("Image read cancelled");
        const size_t count=cancelled?std::min<size_t>(256*1024,bytes.size()-offset):bytes.size()-offset;
        require(bool(f.read(reinterpret_cast<char*>(bytes.data()+offset),count)),"Cannot read input");offset+=count;
    }
    if(cancelled&&cancelled())throw std::runtime_error("Image read cancelled");
    return bytes;
}
int kind(const std::vector<uint8_t>& b) {
    if(b.size()>2&&b[0]==255&&b[1]==216)return 0;
    if(is_avif_input(b.data(),b.size()))return 1;
    if(is_heif_input(b.data(),b.size()))return 7;
    if(b.size()>=2&&((b[0]==255&&b[1]==10)||(b.size()>=12&&!std::memcmp(b.data(),"\0\0\0\x0cJXL \r\n\x87\n",12))))return 3;
    if(b.size()>=4&&b[0]=='I'&&b[1]=='I'&&b[2]==0xbc&&b[3]==1)return 4;
    if(is_regular_image(b.data(),b.size()))return 6;
    return 5; // Sensor formats are validated by LibRaw, never guessed from suffix.
}
// Preview-only reduction, before allocating color-transform intermediates.
// Encoded integer rasters are box filtered; half-float HDR is averaged as float.
template<class Code, bool Half = false>
std::vector<Code> reduce_preview(const Code* source,unsigned& w,unsigned& h,size_t stride,unsigned channels,unsigned edge) {
    const unsigned longest=std::max(w,h);
    if(!edge||longest<=edge)return {};
    const unsigned nw=std::max(1u,unsigned(uint64_t(w)*edge/longest));
    const unsigned nh=std::max(1u,unsigned(uint64_t(h)*edge/longest));
    std::vector<Code> result(size_t(nw)*nh*channels);
    for(unsigned y=0;y<nh;++y)for(unsigned x=0;x<nw;++x) {
        const unsigned x0=unsigned(uint64_t(x)*w/nw),x1=unsigned(uint64_t(x+1)*w/nw);
        const unsigned y0=unsigned(uint64_t(y)*h/nh),y1=unsigned(uint64_t(y+1)*h/nh);
        double sums[4]={};
        for(unsigned sy=y0;sy<y1;++sy)for(unsigned sx=x0;sx<x1;++sx)for(unsigned c=0;c<channels;++c) {
            const auto value=source[size_t(sy)*stride+size_t(sx)*channels+c];
            if constexpr(Half)sums[c]+=half_to_float(value);else sums[c]+=value;
        }
        const double count=double(x1-x0)*(y1-y0);
        for(unsigned c=0;c<channels;++c) {
            if constexpr(Half)result[(size_t(y)*nw+x)*channels+c]=float_to_half(float(sums[c]/count));
            else result[(size_t(y)*nw+x)*channels+c]=Code(sums[c]/count+0.5);
        }
    }
    w=nw;h=nh;return result;
}
template<class Sample, class SdrSample = float>
void jpeg_linear(const std::vector<uint8_t>& bytes,std::vector<Sample>& pixels,unsigned& w,unsigned& h,uhdr_color_gamut_t& gamut,bool& hdr,unsigned thumbnail_edge=0,std::vector<SdrSample>* sdr=nullptr) {
    using Decoder=std::unique_ptr<uhdr_codec_private_t,void(*)(uhdr_codec_private_t*)>;
    Decoder dec(uhdr_create_decoder(),uhdr_release_decoder);
    require(bool(dec),"Cannot allocate JPEG decoder");
    uhdr_compressed_image_t compressed{const_cast<uint8_t*>(bytes.data()),bytes.size(),bytes.size(),UHDR_CG_UNSPECIFIED,UHDR_CT_UNSPECIFIED,UHDR_CR_FULL_RANGE};
        auto status=uhdr_dec_set_out_img_format(dec.get(),UHDR_IMG_FMT_64bppRGBAHalfFloat);
        require(status.error_code==UHDR_CODEC_OK,"Ultra HDR output format failed");
        status=uhdr_dec_set_out_color_transfer(dec.get(),UHDR_CT_LINEAR);
        require(status.error_code==UHDR_CODEC_OK,"Ultra HDR output transfer failed");
    if(uhdr_dec_set_image(dec.get(),&compressed).error_code==UHDR_CODEC_OK&&uhdr_dec_probe(dec.get()).error_code==UHDR_CODEC_OK) {
        require(uhdr_dec_get_image_width(dec.get())>0&&uhdr_dec_get_image_height(dec.get())>0&&fits_working_image(uhdr_dec_get_image_width(dec.get()),uhdr_dec_get_image_height(dec.get())),"JPEG dimensions exceed limit");
        if constexpr(std::is_same_v<Sample,float>) {
            auto source=decode_jpeg_gain_map(bytes.data(),bytes.size(),thumbnail_edge);
            require(bool(source)&&reconstruct_gain_map_f32(source.get(),pixels,gamut,sdr,nullptr,true),"JPEG gain-map F32 reconstruction failed");
            w=source->width;h=source->height;hdr=true;
            return;
        }
        status=uhdr_decode(dec.get());
        require(status.error_code==UHDR_CODEC_OK,std::string("Ultra HDR decode failed: ")+(status.has_detail?status.detail:"no codec detail"));
        const auto* decoded=uhdr_get_decoded_image(dec.get());require(decoded,"Missing Ultra HDR pixels");
        auto reduced=*decoded;const auto* image=&reduced;
        w=image->w;h=image->h;gamut=image->cg;hdr=true;
        auto preview_pixels=reduce_preview<uint16_t,true>(static_cast<const uint16_t*>(image->planes[0]),w,h,size_t(image->stride[0])*4,4,thumbnail_edge);
        if(!preview_pixels.empty()){reduced.w=w;reduced.h=h;reduced.planes[0]=preview_pixels.data();reduced.stride[0]=w;}
        pixels.resize(size_t(w)*h*4);
        for(unsigned y=0;y<h;++y)for(unsigned x=0;x<w*4;++x)
            pixels[size_t(y)*w*4+x]=store_working<Sample>(half_to_float(static_cast<const uint16_t*>(image->planes[0])[size_t(y)*image->stride[0]*4+x]));
        return;
    }
    auto image=decode_jpeg(bytes.data(),bytes.size());w=image.width;h=image.height;hdr=false;
    auto reduced=reduce_preview(image.pixels.data(),w,h,size_t(w)*4,4,thumbnail_edge);
    if(!reduced.empty())image.pixels=std::move(reduced);
    image.width=w;image.height=h;
    regular_to_linear(image,pixels,gamut);
}
ResizeLimits resize_limits_for(const Options& o) {
    ResizeLimits l;
    auto combine = [](unsigned a, unsigned b) -> unsigned {
        if (a && b) return std::min(a, b);
        return a ? a : b;
    };
    l.max_width = combine(o.max_edge, o.max_width);
    l.max_height = combine(o.max_edge, o.max_height);
    l.max_resolution = o.max_resolution;
    return l;
}
ResizeLimits post_resize_limits_for(const Options& o) {
    ResizeLimits l;
    auto combine = [](unsigned a, unsigned b) -> unsigned {
        if (a && b) return std::min(a, b);
        return a ? a : b;
    };
    l.max_width = combine(o.post_max_edge, o.post_max_width);
    l.max_height = combine(o.post_max_edge, o.post_max_height);
    l.max_resolution = o.post_max_resolution;
    return l;
}
}
void validate(const Options& o) {
    output_color::validate_request(o);
    range(static_cast<int>(o.transparency_background),0,3,"transparency background");
    range(static_cast<int>(o.gain_map_reconstruction),0,2,"gain map reconstruction");
    range(static_cast<int>(o.mode),0,1,"mode");range(static_cast<int>(o.target),0,static_cast<int>(Target::jxl_gainmap),"target");
    range(static_cast<int>(o.quality.preset),0,4,"preset");
    range(o.quality.jxl_distance,0,3,"JXL distance");range(o.quality.codec_quality,1,100,"codec quality");
    range(o.quality.jxl_effort,0,10,"JXL effort");
    range(o.quality.avif_speed,0,10,"AVIF speed");
    const auto chroma=o.quality.avif_chroma;
    range(static_cast<int>(chroma),0,static_cast<int>(AvifChroma::yuv422),"AVIF chroma");
    if(chroma!=AvifChroma::automatic) {
        if(o.target!=Target::avif&&o.target!=Target::avif_pq&&o.target!=Target::avif_hlg&&o.target!=Target::avif_gainmap)
            throw std::invalid_argument("--avif-chroma requires an AVIF target");
        const bool lossless=o.quality.preset==Preset::lossless||
            (o.quality.preset==Preset::custom&&o.quality.codec_quality==100);
        if(lossless&&chroma!=AvifChroma::yuv444)
            throw std::invalid_argument("Lossless AVIF requires --avif-chroma 444 when explicitly selecting chroma");
    }
    if(o.quality.avif_depth!=8&&o.quality.avif_depth!=10&&o.quality.avif_depth!=12)throw std::invalid_argument("AVIF depth must be 8, 10 or 12");
    if(o.quality.png_depth!=8&&o.quality.png_depth!=16)throw std::invalid_argument("PNG depth must be 8 or 16");
    if(o.gain_map.scale!=0)range(o.gain_map.scale,1,128,"Gain map scale");
    if(o.gain_map.distance!=-1.f)range(o.gain_map.distance,0,15,"Gain map distance");
    if(o.gain_map.quality!=0)range(o.gain_map.quality,1,100,"Gain map quality");
    if(o.gain_map.depth!=0&&o.gain_map.depth!=8&&o.gain_map.depth!=10&&o.gain_map.depth!=12)
        throw std::invalid_argument("Gain map depth must be 8, 10 or 12");
    range(static_cast<int>(o.gain_map.channels),0,static_cast<int>(GainMapChannels::mono),"Gain map channels");
    range(static_cast<int>(o.gain_map.jxl_mode),0,static_cast<int>(GainMapJxlMode::non_xyb_vardct),"Gain map jxl-mode");
    if(o.gain_map.distance>=0.f&&o.gain_map.quality!=0)
        throw std::invalid_argument("Gain map distance and quality cannot both be set");
    if(o.gain_map.explicitly_set()) {
        if(!gain_target(o.target))
            throw std::invalid_argument("--gain-map requires a gain-map target (jpeg-gainmap, avif-gainmap, jxl-gainmap)");
        if(o.mode==Mode::preserve)
            throw std::invalid_argument("--gain-map cannot be used with --mode preserve; use --mode process");
        if(o.gain_map.distance>=0.f&&o.target!=Target::jxl_gainmap)
            throw std::invalid_argument("Gain map distance is only supported for jxl-gainmap");
        if(o.gain_map.jxl_mode!=GainMapJxlMode::automatic&&o.target!=Target::jxl_gainmap)
            throw std::invalid_argument("Gain map jxl-mode is only supported for jxl-gainmap");
        if(o.gain_map.depth!=0&&o.gain_map.depth!=8&&o.target==Target::jpeg_gainmap)
            throw std::invalid_argument("JPEG gain map only supports 8-bit depth");
        if(o.quality.downsize_gainmap&&o.gain_map.scale!=0)
            throw std::invalid_argument("--downsize-gainmap conflicts with --gain-map scale");
    }
    if(o.mode==Mode::preserve&&o.quality.downsize_gainmap)
        throw std::invalid_argument("--downsize-gainmap cannot be used with --mode preserve; use --mode process");
    range(o.threads,0,65535,"threads");
    range(o.exposure,-3,3,"exposure");range(o.saturation,0,4,"saturation");range(o.max_edge,0,65535,"max edge");
    range(o.max_width,0,65535,"max width");range(o.max_height,0,65535,"max height");
    range(o.post_max_edge,0,65535,"post max edge");
    range(o.post_max_width,0,65535,"post max width");range(o.post_max_height,0,65535,"post max height");
    if(o.rotate_degrees!=0&&o.rotate_degrees!=90&&o.rotate_degrees!=180&&o.rotate_degrees!=270)
        throw std::invalid_argument("rotate must be 0, 90, 180, or 270 degrees");
    range(static_cast<int>(o.flip),0,static_cast<int>(FlipMode::both),"flip mode");
    if(o.crop.active()) {
        if(!o.crop.width||!o.crop.height)
            throw std::invalid_argument("Crop width and height must be positive");
        range(o.crop.width,1,65535,"crop width");
        range(o.crop.height,1,65535,"crop height");
        range(o.crop.x,0,65535,"crop x");
        range(o.crop.y,0,65535,"crop y");
    }
    const bool has_geometry=o.crop.active()||o.rotate_degrees!=0||o.flip!=FlipMode::none;
    const bool has_saturation=o.saturation!=1.f;
    const bool has_resize=resize_limits_for(o).active()||post_resize_limits_for(o).active();
    range(o.sdr_threshold_abl_stops,0,4,"Threshold ABL stops");
    if(std::fmod(o.sdr_threshold_abl_stops,.5f)!=0.f)
        throw std::invalid_argument("Threshold ABL must use half-stop increments");
    range(static_cast<int>(o.sdr_auto_tone_mode),0,1,"SDR auto tone mode");
    range(static_cast<int>(o.sdr_tone_mapper),0,static_cast<int>(SdrToneMapper::mpcvr),"SDR tone mapper");range(static_cast<int>(o.sdr_color_mapping),0,static_cast<int>(SdrColorMapping::ictcp),"SDR color mapping");
    range(o.sdr_shoulder,0,0.99,"SDR shoulder");range(o.sdr_hdr_range_nits,204,10000,"SDR HDR range");
    range(o.sdr_shadows,-1,1,"SDR shadows");range(o.sdr_midtones,-1,1,"SDR midtones");range(o.sdr_highlights,-1,1,"SDR highlights");
    const auto& r=o.raw;range(static_cast<int>(r.hdr_mode),0,2,"RAW HDR mode");range(r.exposure,-3,3,"RAW exposure");range(r.white_balance,0,8,"white balance");range(r.kelvin,2000,12000,"kelvin");
    range(r.highlight_stops,0,3,"highlight stops");range(r.shoulder,0,1,"shoulder");range(r.target_nits,1000,10000,"target nits");
    range(r.shadows,-1,1,"shadows");range(r.midtones,-1,1,"midtones");range(r.highlights,-1,1,"highlights");
    if(o.jpeg_transcoding&&((o.target!=Target::jxl&&o.target!=Target::jxl_gainmap&&o.target!=Target::jpeg&&o.target!=Target::jpeg_gainmap)||o.exposure||has_saturation||has_resize||has_geometry||o.srgb_clamp))throw std::invalid_argument("JPEG transcoding requires JXL or JPEG output without exposure, saturation, resizing, geometry transforms or sRGB clamping");
    if(o.jpeg_transcoding&&(o.target==Target::jxl||o.target==Target::jxl_gainmap)) {
        if(o.mode!=Mode::preserve)throw std::invalid_argument("JPEG transcoding to JXL requires --mode preserve");
        if(!o.keep_exif)throw std::invalid_argument("JPEG transcoding to JXL requires --keep-exif");
    }
    if(o.mode==Mode::preserve) {
        const RawControls d;
        if(o.srgb_clamp||o.exposure||has_saturation||has_resize||has_geometry||o.sdr_tone_map||r.hdr_mode!=RawHdrMode::source||r.exposure||r.auto_exposure||r.white_balance||r.kelvin!=d.kelvin||r.highlight_stops||r.shoulder!=d.shoulder||r.target_nits!=d.target_nits||r.shadows||r.midtones||r.highlights||!r.camera_look||r.linear_hdr||!o.extended_bt2020)
            throw std::invalid_argument("Pixel and RAW controls require --mode process");
        if(o.target==Target::jxl_gainmap&&!o.jpeg_transcoding)throw std::invalid_argument("JXL gain-map output requires Process pixels mode");
        if(output_color::display_hdr(o.target))
            throw std::invalid_argument("An explicit transfer conversion requires --mode process; preserve uses the source transfer");
    }
}
struct ConversionSession::Impl {
    std::filesystem::path input;
    bool from_memory = false;
    bool reuse_render = true;
    std::vector<uint8_t> bytes,exif;
    bool exif_loaded = false;
    std::vector<float> linear;
    std::vector<uint16_t> sdr_base;
    std::vector<float> mapped_sdr;
    float mapped_shoulder=-1.f,mapped_range=-1.f;
    SdrToneMapper mapped_mapper=SdrToneMapper::extended_reinhard;
    SdrColorMapping mapped_color_mapping=SdrColorMapping::max_rgb;
    SdrCurveMode mapped_curve_mode=SdrCurveMode::full_range;
    std::array<float,3> mapped_zones{};
    SdrAutoToneMode mapped_auto_mode=SdrAutoToneMode::bright_highlight;
    bool mapped_auto_range=false,mapped_auto_curve=false;
    std::optional<SdrVideoGamma> mapped_shoulder_gamma;
    bool mapped_threshold=false, mapped_auto_shoulder=false;
    float mapped_abl=0;
    int mapped_cap=0;
    RenderAnalysis analysis;
    unsigned w=0,h=0;
    bool half_jxr=false,scrgb=false,integer_sdr=false;
    uhdr_color_gamut_t gamut=UHDR_CG_BT_709;
    int format=-1;
    std::unique_ptr<avifImage, decltype(&avifImageDestroy)> shared_heif{nullptr, avifImageDestroy};
    std::vector<float> shared_heif_gain_codes;
    std::vector<uint8_t> shared_heif_exif;
    bool shared_heif_gain_loaded = false;
    bool keep_shared_heif = false;
    bool ready=false;
    ImageInfo source;
    std::optional<uhdr_color_gamut_t> destination;
    Options previous;

    // Reuse the previous allocation but keep an incomplete edit out of the cache.
    std::vector<float> copy_for_tone_mapping() {
        std::vector<float> pixels;
        pixels.swap(mapped_sdr);
        pixels=linear;
        return pixels;
    }

    void discard_shared_heif() {
        shared_heif.reset();
        std::vector<float>().swap(shared_heif_gain_codes);
        std::vector<uint8_t>().swap(shared_heif_exif);
        shared_heif_gain_loaded=false;
    }

    void discard_render() {
        ready=false;
        analysis=RenderAnalysis{};
        std::vector<float>().swap(linear);
        std::vector<uint16_t>().swap(sdr_base);
        std::vector<float>().swap(mapped_sdr);
        std::vector<uint8_t>().swap(exif);
        exif_loaded=false;
    }
};
namespace {
bool remove_alpha(const Options& o) {return o.transparency_background==TransparencyBackground::white_remove_alpha||o.transparency_background==TransparencyBackground::black_remove_alpha;}
bool white_background(const Options& o) {return o.transparency_background==TransparencyBackground::white||o.transparency_background==TransparencyBackground::white_remove_alpha;}
bool scrgb_output(const Options& o) {return o.target==Target::jxl_scrgb;}
bool convert_gamut(const Options& o) {return o.convert_gamut && !o.srgb_clamp && !scrgb_output(o);}
bool prepare_animation_rgb8(RegularImage& raster,unsigned primaries,bool opaque_required) {
    if(raster.bits!=8||raster.channels!=4||raster.transfer!=13||
       !raster.floating_pixels.empty())return false;
    if(opaque_required)for(size_t i=3;i<raster.pixels.size();i+=4)if(raster.pixels[i]!=255)return false;
    if(raster.icc.empty()&&raster.primaries==primaries)return true;

    // Normalize to the animation's common gamut while keeping compatible
    // SDR frames in 8-bit RGBA, including when the list contains HDR frames.
    skcms_ICCProfile source{},destination{};
    const skcms_ICCProfile* src=skcms_sRGB_profile();
    const skcms_ICCProfile* dst=src;
    if(!raster.icc.empty()) {
        if(!skcms_Parse(raster.icc.data(),raster.icc.size(),&source))return false;
        src=&source;
    } else if(raster.primaries!=1) {
        if(raster.primaries!=9||!make_bt2020_profile(&source,skcms_sRGB_TransferFunction()))return false;
        src=&source;
    }
    if(primaries==9) {
        if(!make_bt2020_profile(&destination,skcms_sRGB_TransferFunction()))return false;
        dst=&destination;
    }
    const auto format=skcms_PixelFormat_RGBA_8888;
    const auto alpha=skcms_AlphaFormat_Unpremul;
    return skcms_Transform(raster.pixels.data(),format,alpha,src,
                           raster.pixels.data(),format,alpha,dst,raster.pixels.size()/4);
}

bool has_geometry_transform(const Options& o) {
    return o.crop.active() || o.rotate_degrees != 0 || o.flip != FlipMode::none;
}
void gamut_luma_weights(uhdr_color_gamut_t gamut, float& lr, float& lg, float& lb) {
    if (gamut == UHDR_CG_BT_2100) {
        lr = 0.2627f; lg = 0.6780f; lb = 0.0593f;
    } else if (gamut == UHDR_CG_DISPLAY_P3) {
        lr = 0.2289746f; lg = 0.6917385f; lb = 0.0792869f;
    } else {
        lr = 0.2126f; lg = 0.7152f; lb = 0.0722f;
    }
}
void apply_saturation_f32(std::vector<float>& pixels, uhdr_color_gamut_t gamut, float s) {
    if (pixels.empty() || s == 1.f) return;
    float lr = 0.f, lg = 0.f, lb = 0.f;
    gamut_luma_weights(gamut, lr, lg, lb);
    hdr_parallel_pixels(pixels.size() / 4, hdr_pixel_jobs(pixels.size() / 4), [&](size_t begin, size_t end, unsigned) {
        for (size_t px = begin; px < end; ++px) {
            const size_t i = px * 4;
            const float r = pixels[i], g = pixels[i + 1], b = pixels[i + 2];
            const float y = lr * r + lg * g + lb * b;
            pixels[i]     = std::max(0.f, y + (r - y) * s);
            pixels[i + 1] = std::max(0.f, y + (g - y) * s);
            pixels[i + 2] = std::max(0.f, y + (b - y) * s);
        }
    });
}
void apply_saturation_f16(std::vector<uint16_t>& pixels, uhdr_color_gamut_t gamut, float s) {
    if (pixels.empty() || s == 1.f) return;
    float lr = 0.f, lg = 0.f, lb = 0.f;
    gamut_luma_weights(gamut, lr, lg, lb);
    hdr_parallel_pixels(pixels.size() / 4, hdr_pixel_jobs(pixels.size() / 4), [&](size_t begin, size_t end, unsigned) {
        for (size_t px = begin; px < end; ++px) {
            const size_t i = px * 4;
            const float r = half_to_float(pixels[i]), g = half_to_float(pixels[i + 1]), b = half_to_float(pixels[i + 2]);
            const float y = lr * r + lg * g + lb * b;
            pixels[i]     = float_to_half(std::max(0.f, y + (r - y) * s));
            pixels[i + 1] = float_to_half(std::max(0.f, y + (g - y) * s));
            pixels[i + 2] = float_to_half(std::max(0.f, y + (b - y) * s));
        }
    });
}
auto processing_key(const Options& o,int format) {
    const auto& r=o.raw;
    const auto limits=resize_limits_for(o);
    const int raw_kind=format==5?(gain_target(o.target)?2:hdr_target(o.target)?1:0):0;
    return std::make_tuple(o.gain_map_reconstruction==GainMapReconstruction::full_image,remove_alpha(o),remove_alpha(o)&&white_background(o),o.mode,format==5?0.f:o.exposure,o.saturation,limits.max_width,limits.max_height,limits.max_resolution,
        o.crop.x,o.crop.y,o.crop.width,o.crop.height,o.rotate_degrees,o.flip,
        o.srgb_clamp,format==3&&o.extended_bt2020&&!o.srgb_clamp,(format==3||format==4)&&convert_gamut(o),raw_kind,
        format==4 && (linear_jxl(o.target) || (o.mode==Mode::preserve && o.target==Target::jxl)) && !o.exposure && o.saturation==1.f && !limits.active() && !has_geometry_transform(o) && (!convert_gamut(o) || o.mode==Mode::preserve),
        r.hdr_mode,r.exposure,r.white_balance,r.kelvin,r.highlight_stops,r.shoulder,r.target_nits,
        r.shadows,r.midtones,r.highlights,r.camera_look,r.linear_hdr,r.auto_exposure,r.auto_exposure_protect_highlights);
}
auto processing_key_without_resize(const Options& o,int format) {
    const auto& r=o.raw;
    const int raw_kind=format==5?(gain_target(o.target)?2:hdr_target(o.target)?1:0):0;
    return std::make_tuple(o.gain_map_reconstruction==GainMapReconstruction::full_image,remove_alpha(o),remove_alpha(o)&&white_background(o),o.mode,format==5?0.f:o.exposure,o.saturation,
        o.crop.x,o.crop.y,o.crop.width,o.crop.height,o.rotate_degrees,o.flip,
        o.srgb_clamp,format==3&&o.extended_bt2020&&!o.srgb_clamp,(format==3||format==4)&&convert_gamut(o),raw_kind,
        format==4 && (linear_jxl(o.target) || (o.mode==Mode::preserve && o.target==Target::jxl)) && !o.exposure && o.saturation==1.f && !has_geometry_transform(o) && (!convert_gamut(o) || o.mode==Mode::preserve),
        r.hdr_mode,r.exposure,r.white_balance,r.kelvin,r.highlight_stops,r.shoulder,r.target_nits,
        r.shadows,r.midtones,r.highlights,r.camera_look,r.linear_hdr,r.auto_exposure,r.auto_exposure_protect_highlights);
}
void promote_resize_to_post(Options& o) {
    auto combine_u=[](unsigned a,unsigned b)->unsigned {
        if(a&&b)return std::min(a,b);
        return a?a:b;
    };
    auto combine_u64=[](uint64_t a,uint64_t b)->uint64_t {
        if(a&&b)return std::min(a,b);
        return a?a:b;
    };
    o.post_max_edge=combine_u(o.post_max_edge,o.max_edge);
    o.post_max_width=combine_u(o.post_max_width,o.max_width);
    o.post_max_height=combine_u(o.post_max_height,o.max_height);
    o.post_max_resolution=combine_u64(o.post_max_resolution,o.max_resolution);
    o.max_edge=0;
    o.max_width=0;
    o.max_height=0;
    o.max_resolution=0;
}
void optimize_batch_resize(const std::vector<Options*>& items,int format,bool source_gainmap=false) {
    if(items.size()<2)return;
    std::vector<bool> visited(items.size(),false);
    for(size_t i=0;i<items.size();++i) {
        if(visited[i])continue;
        visited[i]=true;
        const auto key=processing_key_without_resize(*items[i],format);
        std::vector<Options*> group;
        group.push_back(items[i]);
        for(size_t j=i+1;j<items.size();++j) {
            if(!visited[j]&&processing_key_without_resize(*items[j],format)==key) {
                visited[j]=true;
                group.push_back(items[j]);
            }
        }
        if(group.size()<2)continue;
        bool has_unresized=false;
        bool has_streamable_gm=false;
        bool all_pure=true;
        bool all_small_pure=true;
        unsigned max_e=0;
        for(Options* opt:group) {
            const auto lim=resize_limits_for(*opt);
            if(!lim.active()) {
                has_unresized=true;
                all_pure=false;
                const bool gm_full=opt->gain_map_reconstruction==GainMapReconstruction::full_image||
                    (opt->gain_map_reconstruction==GainMapReconstruction::automatic&&gain_target(opt->target));
                const bool stream_direct=opt->target==Target::jxl_pq||opt->target==Target::jxl_hlg||opt->target==Target::jxl||
                    opt->target==Target::avif||opt->target==Target::avif_pq||opt->target==Target::avif_hlg||
                    opt->target==Target::png||opt->target==Target::png_hdr||opt->target==Target::png_hlg;
                const bool gm_streamable=source_gainmap&&gm_full&&(format==0||format==1||format==3||format==7)&&
                    ((gain_target(opt->target)&&!has_geometry_transform(*opt))||stream_direct);
                const bool jpeg_streamable=!source_gainmap&&format==0&&stream_direct;
                if((gm_streamable||jpeg_streamable)&&!opt->sdr_tone_map&&!post_resize_limits_for(*opt).active()) {
                    has_streamable_gm=true;
                }
            } else if(lim.is_pure_max_edge()) {
                max_e=std::max(max_e,lim.max_width);
                if(lim.max_width>4096)all_small_pure=false;
            } else {
                all_pure=false;
                all_small_pure=false;
            }
        }
        if(has_unresized) {
            // Preserve the fast streaming gain-map path for the full-res output
            // when all resized siblings are small enough to decode cheaply.
            if(has_streamable_gm&&all_small_pure)continue;
            for(Options* opt:group) {
                if(resize_limits_for(*opt).active())promote_resize_to_post(*opt);
            }
        } else if(all_pure&&max_e>0) {
            if(format==0) {
                bool all_jpeg_streamable=true;
                for(Options* opt:group) {
                    const bool gm_full=opt->gain_map_reconstruction==GainMapReconstruction::full_image||
                        (opt->gain_map_reconstruction==GainMapReconstruction::automatic&&gain_target(opt->target));
                    const bool stream_direct=opt->target==Target::jxl_pq||opt->target==Target::jxl_hlg||opt->target==Target::jxl||
                        opt->target==Target::avif||opt->target==Target::avif_pq||opt->target==Target::avif_hlg||
                        opt->target==Target::png||opt->target==Target::png_hdr||opt->target==Target::png_hlg;
                    if(opt->sdr_tone_map||post_resize_limits_for(*opt).active()||!stream_direct||(source_gainmap&&!gm_full)) {
                        all_jpeg_streamable=false;
                        break;
                    }
                }
                if(all_jpeg_streamable)continue;
            }
            for(Options* opt:group) {
                const auto lim=resize_limits_for(*opt);
                if(lim.max_width<max_e) {
                    promote_resize_to_post(*opt);
                    opt->max_edge=max_e;
                }
            }
        }
    }
}
}
ConversionSession::ConversionSession(const std::filesystem::path& input):impl_(new Impl) {impl_->input=input;}
ConversionSession::ConversionSession(std::vector<uint8_t> input_bytes):impl_(new Impl) {
    impl_->from_memory=true;
    impl_->bytes=std::move(input_bytes);
}
ConversionSession::~ConversionSession()=default;
void ConversionSession::set_render_reuse(bool enabled) { impl_->reuse_render=enabled; }
Result convert(const std::filesystem::path& input,const std::filesystem::path& output,const Options& o) {
    ConversionSession session(input);
    session.set_render_reuse(false);
    return session.convert(output,o);
}
BufferResult convert_bytes(const uint8_t* input,size_t size,const Options& o,const std::function<bool()>& cancelled) {
    require(input&&size>0&&size<=512u*1024*1024,"Input must be 1 byte to 512 MiB");
    ConversionSession session(std::vector<uint8_t>(input,input+size));
    session.set_render_reuse(false);
    return session.convert_bytes(o,cancelled);
}
BufferResult convert_bytes(const std::vector<uint8_t>& input,const Options& o,const std::function<bool()>& cancelled) {
    return convert_bytes(input.data(),input.size(),o,cancelled);
}
Result ConversionSession::convert(const std::filesystem::path& output,const Options& o) {
    return convert_frames(output,o,false,{},{});
}
BufferResult ConversionSession::convert_bytes(const Options& o,const std::function<bool()>& cancelled) {
    validate(o);
    load(cancelled);
    BufferResult out;
    out.result=run({},o,nullptr,cancelled,nullptr,nullptr,&out.data);
    return out;
}

void ConversionSession::prefetch(size_t max_bytes,const std::function<bool()>& cancelled) {
    auto& cache=*impl_;
    if(cache.from_memory || !cache.bytes.empty() || cache.format>=0)return;
    require(std::filesystem::is_regular_file(cache.input),"Input must be a regular file");
    cache.bytes=read(cache.input,cancelled,max_bytes);
}

void ConversionSession::load(const std::function<bool()>& cancelled) {
    auto& cache=*impl_;
    if(cache.format>=0)return;
    if(cancelled&&cancelled())throw std::runtime_error("Image read cancelled");
    prefetch(512u*1024*1024,cancelled);
    const auto& source=cache.bytes;
    require(!source.empty()&&source.size()<=512u*1024*1024,"Input must be 1 byte to 512 MiB");
    const int format=kind(source);
    const bool sequence_capable_raster=format==6&&
        ((source.size()>=6&&!std::memcmp(source.data(),"GIF",3))||
         (source.size()>=12&&!std::memcmp(source.data()+8,"WEBP",4))||
         (source.size()>=8&&!std::memcmp(source.data(),"\x89PNG\r\n\x1a\n",8)));
    if(format!=5&&(format!=6||sequence_capable_raster)) {
        cache.source=inspect_bytes(source);
        const auto& info=cache.source;
        cache.half_jxr=format==4&&info.hdr&&info.bits==16;
        cache.integer_sdr=!info.hdr&&(format==0||format==1||format==7||
            (format==3&&!info.animated&&is_integer_jxl(source.data(),source.size())));
    }
    cache.format=format;
}

void ConversionSession::read_frames(const Options& o,const AnimationFrameReader& frame,
                                    const std::function<bool()>& cancelled) {
    const auto& cache=*impl_;const auto& bytes=cache.bytes;
    JxrcThreadBudget budget(o.threads);
    if(cache.format==6) {
        require(decode_raster_animation(bytes.data(),bytes.size(),frame,false,cancelled),"Unsupported raster animation");
        return;
    }
    if(cache.format==7) {
        require(decode_heif_animation(bytes.data(),bytes.size(),frame,false,cancelled),"No HEIF sequence track");
        return;
    }
    const int rc=cache.format==1?decode_avif_animation(bytes.data(),bytes.size(),frame,cancelled):
        decode_jxl_animation(bytes.data(),bytes.size(),
            cache.source.scrgb?convert_gamut(o):(o.extended_bt2020&&!o.srgb_clamp),frame,cancelled);
    require(rc==0,"Animation decode failed (codec "+std::to_string(rc)+")");
}

namespace {
Options animation_options(const Options& o,const ImageInfo& source) {
    auto frame_options=o;
    if(o.mode==Mode::preserve) {
        // Coalesced JXL/AVIF frames and blended APNG frames may need encoding
        // from linear working pixels. Retain the source transfer when possible.
        const bool pq=source.transfer=="PQ",hlg=source.transfer=="HLG";
        if(source.hdr) {
            require(o.target==Target::png||o.target==Target::jxl||o.target==Target::avif||linear_jxl(o.target),
                "This target cannot preserve the animated HDR source; use Process pixels mode");
            if(o.target==Target::jxl)
                frame_options.target=pq?Target::jxl_pq:hlg?Target::jxl_hlg:Target::jxl_linear;
            if(o.target==Target::png)frame_options.target=hlg?Target::png_hlg:Target::png_hdr;
            if(o.target==Target::avif)frame_options.target=hlg?Target::avif_hlg:Target::avif_pq;
        }
        frame_options.mode=Mode::process;
        frame_options.export_color_space=ExportColorSpace::preserve;
        frame_options.jpeg_transcoding=false;
    }
    return frame_options;
}

AnimationEncoding animation_encoding(const Options& o,const ImageInfo& source,Result& result) {
    using T=Target;
    using A=AnimationTransfer;
    AnimationEncoding encoding{};
    switch(o.target) {
    case T::avif:case T::avif_pq:case T::avif_hlg:
        encoding.format=AnimationFormat::avif;result.encoding="Animated AVIF";break;
    case T::jxl:case T::jxl_pq:case T::jxl_hlg:case T::jxl_linear:case T::jxl_scrgb:
        encoding.format=AnimationFormat::jxl;result.encoding="Animated JXL";break;
    case T::png:case T::png_hdr:case T::png_hlg:
        encoding.format=AnimationFormat::png;result.encoding="APNG";break;
    case T::webp:
        encoding.format=AnimationFormat::webp;result.encoding="Animated WebP";break;
    default:throw std::invalid_argument("--animated requires an AVIF, JXL, PNG or WebP target without a gain map");
    }
    encoding.transfer=hlg_target(o.target)?A::hlg:output_color::display_hdr(o.target)?A::pq:
        scrgb_output(o)?A::scrgb:linear_jxl(o.target)?A::linear:A::sdr;
    const bool sdr=encoding.transfer==A::sdr;
    result.transfer=sdr?13:encoding.transfer==A::pq?16:encoding.transfer==A::hlg?18:8;
    const auto policy=output_color::resolve(o,source.source_primaries,source.scrgb,source.extended_rgb,source.hdr);
    if(source.source_primaries==ColorPrimaries::custom) {
        require(!policy.strict,"Cannot preserve a custom profile in an animation. Use --mode process");
        result.color_fallback=!policy.force_render;
    }
    const auto gamut=policy.destination.value_or(source.wide_gamut?UHDR_CG_BT_2100:UHDR_CG_BT_709);
    encoding.primaries=scrgb_output(o)?1:gamut==UHDR_CG_BT_2100?9:gamut==UHDR_CG_DISPLAY_P3?12:1;
    encoding.bits=sdr&&source.bits<=8?8:16;
    if(encoding.format==AnimationFormat::webp)encoding.bits=8;
    if(encoding.format==AnimationFormat::png&&sdr&&!o.quality.auto_bit_depth)encoding.bits=o.quality.png_depth;
    if(encoding.format==AnimationFormat::avif) {
        StillEncodeQuality quality(int(o.quality.preset),o.quality.jxl_distance,o.quality.codec_quality,o.quality.avif_depth);
        quality.source_bits=sdr?source.bits:std::max(10u,source.bits);
        encoding.bits=quality.avif_depth();
        if(!sdr&&encoding.bits<10)throw std::invalid_argument("HDR AVIF animation requires at least 10 bits");
    }
    encoding.width=source.width;
    encoding.height=source.height;
    encoding.delay_us=100000; // No positive delay in the input.
    return encoding;
}
}

Result ConversionSession::convert_animation(const std::filesystem::path& output,const Options& o,
                                             const std::function<bool()>& cancelled) {
    validate(o);
    if(o.jpeg_transcoding)
        throw std::invalid_argument("--animated does not support JPEG transcoding");
    require(!output.empty(),"Empty output path");
    std::error_code ec;
    require(!std::filesystem::equivalent(impl_->input,output,ec),"Input and output refer to the same file");
    load(cancelled);
    const auto& source=impl_->source;
    require(source.animated,"--animated requires an animated input");
    const auto options=animation_options(o,source);
    Result result;
    auto encoding=animation_encoding(options,source,result);
    if(!o.overwrite&&std::filesystem::exists(std::filesystem::symlink_status(output))) {
        result.skipped=true;
        return result;
    }
    Staging stage(output);
    std::unique_ptr<AnimationEncoder> encoder;
    std::vector<float> stack;
    double remainder_us=0;
    read_frames(options,[&](DecodedAnimationFrame&& decoded) {
        std::vector<uint8_t> first_exif;
        if(!encoder&&o.keep_exif&&!decoded.image.exif.empty())first_exif=decoded.image.exif;
        auto frame=AnimationImageRenderer::render_frame(*this,options,encoding,{},cancelled,&decoded);
        if(!encoder) {
            // Use the actual oriented, resized canvas, including odd dimensions.
            result.width=encoding.width=frame.width;
            result.height=encoding.height=frame.height;
            encoding.plays=decoded.plays;
            if(!first_exif.empty()) {
                prepare_export_exif(first_exif,encoding.width,encoding.height);
                encoding.exif=std::move(first_exif);
            }
            encoder=std::make_unique<AnimationEncoder>(stage.file,encoding,options);
        }
        require(frame.width==encoding.width&&frame.height==encoding.height,"Animation canvas changed size");
        // Carry fractional ticks forward so non-integral frame rates stay in sync.
        const double minimum_us=encoding.format==AnimationFormat::webp?1000.:1.;
        const double duration=decoded.duration_seconds>0?decoded.duration_seconds*1e6:encoding.delay_us;
        const double us=std::max(minimum_us,duration)+remainder_us;
        require(us<=std::numeric_limits<unsigned>::max(),"Animation frame duration is too long");
        const auto delay=unsigned(std::round(us));
        remainder_us=us-delay;
        if(!frame.rgba8.empty())encoder->add(frame.rgba8,delay);
        else encoder->add(compose_animation_frame(std::move(frame),encoding,{},options,stack),delay);
    },cancelled);
    require(bool(encoder),"Animation contains no image frames");
    encoder->finish(cancelled);
    if(cancelled&&cancelled())throw std::runtime_error("Animation conversion cancelled");
    stage.publish(output,o.overwrite);
    return result;
}

BufferResult ConversionSession::convert_animation_bytes(const Options& o,const std::function<bool()>& cancelled) {
    validate(o);
    if(o.jpeg_transcoding)
        throw std::invalid_argument("--animated does not support JPEG transcoding");
    load(cancelled);
    const auto& source=impl_->source;
    require(source.animated,"--animated requires an animated input");
    const auto options=animation_options(o,source);
    BufferResult out;
    auto& result=out.result;
    auto encoding=animation_encoding(options,source,result);
    std::unique_ptr<AnimationEncoder> encoder;
    std::vector<float> stack;
    double remainder_us=0;
    read_frames(options,[&](DecodedAnimationFrame&& decoded) {
        std::vector<uint8_t> first_exif;
        if(!encoder&&o.keep_exif&&!decoded.image.exif.empty())first_exif=decoded.image.exif;
        auto frame=AnimationImageRenderer::render_frame(*this,options,encoding,{},cancelled,&decoded);
        if(!encoder) {
            result.width=encoding.width=frame.width;
            result.height=encoding.height=frame.height;
            encoding.plays=decoded.plays;
            if(!first_exif.empty()) {
                prepare_export_exif(first_exif,encoding.width,encoding.height);
                encoding.exif=std::move(first_exif);
            }
            encoder=std::make_unique<AnimationEncoder>(out.data,encoding,options);
        }
        require(frame.width==encoding.width&&frame.height==encoding.height,"Animation canvas changed size");
        const double minimum_us=encoding.format==AnimationFormat::webp?1000.:1.;
        const double duration=decoded.duration_seconds>0?decoded.duration_seconds*1e6:encoding.delay_us;
        const double us=std::max(minimum_us,duration)+remainder_us;
        require(us<=std::numeric_limits<unsigned>::max(),"Animation frame duration is too long");
        const auto delay=unsigned(std::round(us));
        remainder_us=us-delay;
        if(!frame.rgba8.empty())encoder->add(frame.rgba8,delay);
        else encoder->add(compose_animation_frame(std::move(frame),encoding,{},options,stack),delay);
    },cancelled);
    require(bool(encoder),"Animation contains no image frames");
    encoder->finish(cancelled);
    if(cancelled&&cancelled())throw std::runtime_error("Animation conversion cancelled");
    require(!out.data.empty(),"Encoder produced no output");
    return out;
}

Result ConversionSession::convert_frames(const std::filesystem::path& output,const Options& o,bool rename_conflicts,
                                          const std::function<bool()>& cancelled,
                                          const std::function<void(const std::filesystem::path&)>& published) {
    validate(o);
    require(!output.empty(),"Empty output path");
    load(cancelled);
    if(!impl_->source.animated) {
        const auto result=run(output,o,nullptr,cancelled);
        if(published&&!result.skipped)published(output);
        return result;
    }

    const auto frame_options=animation_options(o,impl_->source);
    Result first;
    bool wrote=false;
    unsigned index=0;
    read_frames(frame_options,[&](DecodedAnimationFrame&& frame) {
        if(cancelled&&cancelled())throw std::runtime_error("Animation conversion cancelled");
        const auto number=std::to_string(++index);
        auto stem=output.stem();
        stem+="_frame_"+std::string(number.size()<6?6-number.size():0,'0')+number;
        const auto path_for=[&](unsigned suffix) {
            auto name=stem;
            if(suffix>1)name+="_"+std::to_string(suffix);
            name+=output.extension();
            return output.parent_path()/name;
        };
        auto path=path_for(1);
        if(rename_conflicts) {
            unsigned suffix=2;
            while(std::filesystem::exists(std::filesystem::symlink_status(path)))path=path_for(suffix++);
        }
        const auto result=run(path,frame_options,nullptr,cancelled,nullptr,&frame);
        if(!wrote)first=result;
        first.color_fallback|=result.color_fallback;
        if(!result.skipped) {
            wrote=true;
            if(published)published(path);
        }
    },cancelled);
    require(index!=0,"Animation contains no image frames");
    return first;
}

std::vector<BatchResult> ConversionSession::convert_batch(const std::vector<BatchOutput>& outputs,
                                                          const std::function<bool()>& cancelled) {
    if(outputs.empty())return {};
    for(const auto& item:outputs) {
        validate(item.options);
        require(!item.output.empty(),"Empty output path");
        std::error_code ec;
        require(!std::filesystem::equivalent(impl_->input,item.output,ec),"Input and output refer to the same file");
        if(item.kind==BatchOutputKind::animated&&item.options.jpeg_transcoding)
            throw std::invalid_argument("--animated does not support JPEG transcoding");
    }
    load(cancelled);
    const auto& source=impl_->source;
    std::vector<BatchResult> results(outputs.size());
    if(!source.animated) {
        for(const auto& item:outputs) {
            if(item.kind==BatchOutputKind::animated)
                throw std::runtime_error("--animated requires an animated input");
            if(item.kind==BatchOutputKind::still_frame&&item.frame_index>0)
                throw std::runtime_error("Requested frame index "+std::to_string(item.frame_index)+" exceeds input frame count (1)");
        }
        std::vector<Options> effective_options;
        effective_options.reserve(outputs.size());
        std::vector<Options*> process_opts;
        for(const auto& item:outputs) {
            effective_options.push_back(item.options);
        }
        for(size_t idx=0;idx<outputs.size();++idx) {
            const auto& item=outputs[idx];
            auto& opt=effective_options[idx];
            const bool will_skip=!opt.overwrite&&std::filesystem::exists(std::filesystem::symlink_status(item.output));
            if(!will_skip&&opt.mode==Mode::process)process_opts.push_back(&opt);
        }
        optimize_batch_resize(process_opts,impl_->format,source.gainmap);
        std::vector<size_t> exec_order;
        exec_order.reserve(outputs.size());
        std::vector<bool> grouped(outputs.size(),false);
        for(size_t i=0;i<outputs.size();++i) {
            if(grouped[i])continue;
            grouped[i]=true;
            const auto key=processing_key(effective_options[i],impl_->format);
            std::vector<size_t> resized_idxs,full_idxs;
            if(post_resize_limits_for(effective_options[i]).active())resized_idxs.push_back(i);
            else full_idxs.push_back(i);
            for(size_t j=i+1;j<outputs.size();++j) {
                if(!grouped[j]&&processing_key(effective_options[j],impl_->format)==key) {
                    grouped[j]=true;
                    if(post_resize_limits_for(effective_options[j]).active())resized_idxs.push_back(j);
                    else full_idxs.push_back(j);
                }
            }
            // Run resized outputs first so the unresized full-res output runs last
            // with single_use = true and can release cache.linear before encoding.
            exec_order.insert(exec_order.end(),resized_idxs.begin(),resized_idxs.end());
            exec_order.insert(exec_order.end(),full_idxs.begin(),full_idxs.end());
        }
        struct SharedHeifGuard {
            Impl& cache;
            ~SharedHeifGuard() { cache.keep_shared_heif=false; }
        } shared_heif_guard{*impl_};
        for(size_t step=0;step<exec_order.size();++step) {
            const size_t idx=exec_order[step];
            const bool keep_for_next=(step+1<exec_order.size())&&
                (processing_key(effective_options[idx],impl_->format)==processing_key(effective_options[exec_order[step+1]],impl_->format));
            bool keep_heif_for_later=false;
            if(impl_->format==7) {
                for(size_t next=step+1;next<exec_order.size();++next) {
                    const size_t nidx=exec_order[next];
                    const auto& nopt=effective_options[nidx];
                    const bool will_skip=!nopt.overwrite&&std::filesystem::exists(std::filesystem::symlink_status(outputs[nidx].output));
                    if(!will_skip&&nopt.mode==Mode::process) {
                        keep_heif_for_later=true;
                        break;
                    }
                }
            }
            impl_->keep_shared_heif=keep_heif_for_later;
            set_render_reuse(keep_for_next);
            const auto result=run(outputs[idx].output,effective_options[idx],nullptr,cancelled);
            results[idx].result=result;
            if(!result.skipped)results[idx].written.push_back(outputs[idx].output);
        }
        return results;
    }

    struct BatchJob {
        size_t index = 0;
        Options options;
        AnimationEncoding encoding{};
        bool active = true;
        bool jxl_bt2020 = false;
        std::optional<Staging> stage;
        std::unique_ptr<AnimationEncoder> encoder;
        std::vector<float> stack;
        double remainder_us = 0;
        bool done = false;
        bool wrote = false;
    };
    std::vector<BatchJob> jobs(outputs.size());
    for(size_t idx=0;idx<outputs.size();++idx) {
        const auto& item=outputs[idx];
        auto& job=jobs[idx];
        job.index=idx;
        job.options=animation_options(item.options,source);
        job.jxl_bt2020=(impl_->format==3)&&
            (source.scrgb?convert_gamut(job.options):(job.options.extended_bt2020&&!job.options.srgb_clamp));
        if(item.kind==BatchOutputKind::animated) {
            job.encoding=animation_encoding(job.options,source,results[idx].result);
        }
        if(item.kind==BatchOutputKind::animated||item.kind==BatchOutputKind::still_frame||item.kind==BatchOutputKind::still_last_frame) {
            if(!item.options.overwrite&&std::filesystem::exists(std::filesystem::symlink_status(item.output))) {
                results[idx].result.skipped=true;
                job.active=false;
            }
        }
    }

    for(bool bt2020_group:{false,true}) {
        std::vector<BatchJob*> group;
        for(auto& job:jobs) {
            if(job.active&&job.jxl_bt2020==bt2020_group)group.push_back(&job);
        }
        if(group.empty())continue;
        std::vector<Options*> group_opts;
        group_opts.reserve(group.size());
        for(auto* job:group)group_opts.push_back(&job->options);
        optimize_batch_resize(group_opts,6);

        bool all_still=true;
        bool need_last=false;
        unsigned max_still=0;
        for(const auto* job:group) {
            const auto& item=outputs[job->index];
            if(item.kind==BatchOutputKind::still_last_frame) {
                need_last=true;
                all_still=false;
            } else if(item.kind!=BatchOutputKind::still_frame) {
                all_still=false;
            } else {
                max_still=std::max(max_still,item.frame_index);
            }
        }

        const Options group_options=group.front()->options;
        unsigned frame_idx=0;
        bool early_stop=false;
        std::optional<DecodedAnimationFrame> last_decoded;
        const auto stop_cb=[&]{return early_stop||(cancelled&&cancelled());};

        try {
            read_frames(group_options,[&](DecodedAnimationFrame&& decoded) {
                if(early_stop)return;
                std::vector<BatchJob*> frame_jobs;
                for(auto* job:group) {
                    const auto& item=outputs[job->index];
                    if(item.kind==BatchOutputKind::still_last_frame)continue;
                    if(item.kind!=BatchOutputKind::still_frame||item.frame_index==frame_idx)
                        frame_jobs.push_back(job);
                }
                if(!frame_jobs.empty()) {
                    struct FrameCacheGuard {
                        Impl& cache;
                        explicit FrameCacheGuard(Impl& c):cache(c){cache.discard_render();}
                        ~FrameCacheGuard(){cache.discard_render();}
                    } guard{*impl_};
                    for(size_t k=0;k<frame_jobs.size();++k) {
                        auto& job=*frame_jobs[k];
                        const auto& item=outputs[job.index];
                        auto& out=results[job.index];
                        const bool keep_cache=(k>0);
                        const bool keep_dec=(k+1<frame_jobs.size())||need_last;
                        if(item.kind==BatchOutputKind::animated) {
                            std::vector<uint8_t> first_exif;
                            if(!job.encoder&&item.options.keep_exif&&!decoded.image.exif.empty())
                                first_exif=decoded.image.exif;
                            auto frame=AnimationImageRenderer::render_frame(*this,job.options,job.encoding,{},cancelled,&decoded,keep_cache,keep_dec);
                            if(!job.encoder) {
                                out.result.width=job.encoding.width=frame.width;
                                out.result.height=job.encoding.height=frame.height;
                                job.encoding.plays=decoded.plays;
                                if(!first_exif.empty()) {
                                    prepare_export_exif(first_exif,job.encoding.width,job.encoding.height);
                                    job.encoding.exif=std::move(first_exif);
                                }
                                job.stage.emplace(item.output);
                                job.encoder=std::make_unique<AnimationEncoder>(job.stage->file,job.encoding,job.options);
                            }
                            require(frame.width==job.encoding.width&&frame.height==job.encoding.height,"Animation canvas changed size");
                            const double minimum_us=job.encoding.format==AnimationFormat::webp?1000.:1.;
                            const double duration=decoded.duration_seconds>0?decoded.duration_seconds*1e6:job.encoding.delay_us;
                            const double us=std::max(minimum_us,duration)+job.remainder_us;
                            require(us<=std::numeric_limits<unsigned>::max(),"Animation frame duration is too long");
                            const auto delay=unsigned(std::round(us));
                            job.remainder_us=us-delay;
                            if(!frame.rgba8.empty())job.encoder->add(frame.rgba8,delay);
                            else job.encoder->add(compose_animation_frame(std::move(frame),job.encoding,{},job.options,job.stack),delay);
                        } else if(item.kind==BatchOutputKind::still_frame) {
                            const auto r=run(item.output,job.options,nullptr,cancelled,nullptr,&decoded,nullptr,keep_cache,keep_dec);
                            out.result=r;
                            if(!r.skipped)out.written.push_back(item.output);
                            job.done=true;
                        } else {
                            const auto number=std::to_string(frame_idx+1);
                            auto stem=item.output.stem();
                            stem+="_frame_"+std::string(number.size()<6?6-number.size():0,'0')+number;
                            stem+=item.output.extension();
                            const auto path=item.output.parent_path()/stem;
                            const auto r=run(path,job.options,nullptr,cancelled,nullptr,&decoded,nullptr,keep_cache,keep_dec);
                            if(!job.wrote)out.result=r;
                            out.result.color_fallback|=r.color_fallback;
                            if(!r.skipped) {
                                job.wrote=true;
                                out.written.push_back(path);
                            }
                        }
                    }
                }
                if(need_last)last_decoded=std::move(decoded);
                ++frame_idx;
                if(all_still&&frame_idx>max_still)early_stop=true;
            },stop_cb);
        } catch(const std::exception&) {
            if(!early_stop||(cancelled&&cancelled()))throw;
        }

        require(frame_idx!=0,"Animation contains no image frames");
        if(need_last) {
            require(last_decoded.has_value(),"Animation contains no image frames");
            std::vector<BatchJob*> last_jobs;
            for(auto* job:group) {
                if(outputs[job->index].kind==BatchOutputKind::still_last_frame)last_jobs.push_back(job);
            }
            struct FrameCacheGuard {
                Impl& cache;
                explicit FrameCacheGuard(Impl& c):cache(c){cache.discard_render();}
                ~FrameCacheGuard(){cache.discard_render();}
            } guard{*impl_};
            for(size_t k=0;k<last_jobs.size();++k) {
                auto& job=*last_jobs[k];
                const auto& item=outputs[job.index];
                auto& out=results[job.index];
                const bool keep_cache=(k>0);
                const bool keep_dec=(k+1<last_jobs.size());
                const auto r=run(item.output,job.options,nullptr,cancelled,nullptr,&*last_decoded,nullptr,keep_cache,keep_dec);
                out.result=r;
                if(!r.skipped)out.written.push_back(item.output);
                job.done=true;
            }
            last_decoded.reset();
        }
        for(auto* job:group) {
            const auto& item=outputs[job->index];
            auto& out=results[job->index];
            if(item.kind==BatchOutputKind::still_frame) {
                require(job->done,"Requested frame index "+std::to_string(item.frame_index)+
                    " exceeds animation frame count ("+std::to_string(frame_idx)+")");
            } else if(item.kind==BatchOutputKind::animated) {
                require(bool(job->encoder),"Animation contains no image frames");
                job->encoder->finish(cancelled);
                if(cancelled&&cancelled())throw std::runtime_error("Animation conversion cancelled");
                job->stage->publish(item.output,item.options.overwrite);
                out.written.push_back(item.output);
            }
        }
    }
    return results;
}

AnimationFrame AnimationImageRenderer::render(const std::filesystem::path& input,const Options& options,
                                      const AnimationEncoding& encoding,const AnimationPlacement& placement,
                                      const std::function<bool()>& cancelled) {
    ConversionSession session(input);
    return render_frame(session,options,encoding,placement,cancelled,nullptr);
}

void AnimationImageRenderer::render_frames(const std::filesystem::path& input,const Options& options,
                                           const AnimationEncoding& encoding,const AnimationPlacement& placement,
                                           const std::function<void(AnimationFrame&&)>& consume,
                                           const std::function<bool()>& cancelled) {
    ConversionSession session(input);
    session.load(cancelled);
    if(!session.impl_->source.animated) {
        consume(render_frame(session,options,encoding,placement,cancelled,nullptr));
        return;
    }
    session.read_frames(options,[&](DecodedAnimationFrame&& frame) {
        consume(render_frame(session,options,encoding,placement,cancelled,&frame));
    },cancelled);
}

AnimationFrame AnimationImageRenderer::render_frame(ConversionSession& session,const Options& options,
                                      const AnimationEncoding& encoding,const AnimationPlacement& placement,
                                      const std::function<bool()>& cancelled,DecodedAnimationFrame* decoded,
                                      bool keep_frame_cache,bool keep_decoded) {
    auto o=options;
    o.mode=Mode::process;
    const bool sdr=encoding.transfer==AnimationTransfer::sdr;
    if(o.sdr_shoulder_gamma&&encoding.video)o.sdr_shoulder_gamma=encoding.video_gamma;
    o.target=sdr?Target::png:Target::png_hdr;
    o.quality.avif_chroma=AvifChroma::automatic;
    o.keep_exif=false;
    o.jpeg_transcoding=false;
    // The animation's shared gamut is applied after HDR tone mapping.
    o.srgb_clamp=false;
    o.export_color_space=ExportColorSpace::automatic;
    if(!sdr)o.sdr_tone_map=false;
    AnimationFrame frame;
    const bool direct=sdr&&(encoding.primaries==1||encoding.primaries==9)&&
        (encoding.video||encoding.format==AnimationFormat::gif||encoding.format==AnimationFormat::webp)&&
        placement.stack==AnimationStack::off&&placement.resize==AnimationResize::off;
    session.run({},o,&frame,cancelled,direct?&encoding:nullptr,decoded,nullptr,keep_frame_cache,keep_decoded);
    return frame;
}
Result ConversionSession::run(const std::filesystem::path& output,const Options& requested,AnimationFrame* frame,
                              const std::function<bool()>& cancelled,const AnimationEncoding* direct_frame,DecodedAnimationFrame* decoded,
                              std::vector<uint8_t>* memory_output,bool keep_frame_cache,bool keep_decoded) {
    auto o=requested;
    auto& cache=*impl_;const auto& input=cache.input;

    JxrcThreadBudget thread_budget(o.threads);
    validate(o);require(frame||memory_output||!output.empty(),"Empty output path");
    std::error_code ec;
    require(frame||memory_output||!std::filesystem::equivalent(input,output,ec),"Input and output refer to the same file");
    if(!frame&&!memory_output&&!o.overwrite && std::filesystem::exists(std::filesystem::symlink_status(output))) {
        Result skipped;skipped.skipped=true;return skipped;
    }
    load(cancelled);
    const auto& bytes=cache.bytes;
    const int format=decoded?6:cache.format;
    if(decoded&&!keep_frame_cache)cache.discard_render();
    if(!o.sdr_tone_map)std::vector<float>().swap(cache.mapped_sdr);
    std::optional<RegularImage> raster_storage;
    auto* regular=decoded?&decoded->image:nullptr;
    const auto load_regular=[&] {
        if(regular)return;
        raster_storage.emplace(format==0?decode_jpeg(bytes.data(),bytes.size()):decode_regular(bytes.data(),bytes.size()));
        regular=&*raster_storage;
    };
    auto limits=resize_limits_for(o);
    auto post_limits=post_resize_limits_for(o);
    const bool has_geometry=has_geometry_transform(o);
    const bool has_saturation=o.saturation!=1.f;
    const bool requested_has_resize=limits.active()||post_limits.active();
    if(format==6 && !decoded && !cache.source.width) {
        if(limits.active() && !o.exposure && !has_saturation && !has_geometry && o.mode==Mode::process)
            cache.source=inspect_regular(bytes.data(),bytes.size());
        else {
            load_regular();
            cache.source=inspect_regular(*regular);
        }
    }
    // A limit that does not reduce the image must not invalidate direct ICC
    // or gain-map transfer. RAW dimensions are resolved by the RAW renderer.
    const unsigned known_w=decoded?regular->width:cache.source.width;
    const unsigned known_h=decoded?regular->height:cache.source.height;
    if(known_w && known_h && !has_geometry && !limits.would_resize_any_orientation(known_w,known_h)) {
        limits={};
        o.max_edge=0;o.max_width=0;o.max_height=0;o.max_resolution=0;
    }
    if(known_w && known_h && !has_geometry && !post_limits.would_resize_any_orientation(known_w,known_h)) {
        post_limits={};
        o.post_max_edge=0;o.post_max_width=0;o.post_max_height=0;o.post_max_resolution=0;
    }
    const auto source=decoded&&!decoded->linear_gamut?inspect_regular(*regular).source_primaries:cache.source.source_primaries;
    const bool gainmap=!decoded&&cache.source.gainmap;
    const bool source_hdr=cache.source.hdr||(decoded&&decoded->image.hdr());
    const bool sdr_target=o.target==Target::jpeg||o.target==Target::jxl||o.target==Target::avif||o.target==Target::png||o.target==Target::webp;
    // Rendering just the SDR base does not reconstruct HDR pixels.
    const bool render_hdr=gainmap?(!sdr_target || o.gain_map_reconstruction==GainMapReconstruction::full_image):source_hdr;
    const bool keep_extended=format==3 && cache.source.extended_rgb && !o.extended_bt2020;
    // Animation canvas rendering owns its own final color conversion.
    const auto policy=frame?output_color::Policy{}:output_color::resolve(o,source,cache.source.scrgb,
        cache.source.extended_rgb && !keep_extended,render_hdr && !keep_extended);
    o.srgb_clamp=policy.clamp;
    if(policy.strict && cache.source.scrgb)o.convert_gamut=true;
    std::optional<Staging> stage;
    std::optional<ScopedMemoryOutput> memory_scope;
    if(memory_output) {
        memory_output->clear();
        memory_scope.emplace(*memory_output);
    } else if(!frame) {
        stage.emplace(output);
    }
    const auto path=stage?stage->file.u8string():std::string{};
    StillEncodeQuality q(static_cast<int>(o.quality.preset),o.quality.jxl_distance,o.quality.codec_quality,
                         o.quality.avif_depth,o.quality.downsize_gainmap,o.quality.jxl_effort,
                         o.quality.avif_speed,o.quality.avif_chroma);
    if(sdr_target&&!frame&&o.image_gamma!=SdrVideoGamma::automatic) {
        q.image_gamma=o.image_gamma;
        if(o.sdr_shoulder_gamma)o.sdr_shoulder_gamma=o.image_gamma;
    }
    q.gain_map=o.gain_map;
    q.transparency_background_white=white_background(o);q.remove_alpha=remove_alpha(o);
    q.jxl_xyb=o.quality.jxl_xyb;
    q.progressive=o.quality.progressive;
    q.jxl_progressive_dc=o.quality.jxl_progressive_dc;
    q.jxl_progressive_ac=o.quality.jxl_progressive_ac;
    q.png_bits=o.quality.png_depth;q.png_auto_bits=o.quality.auto_bit_depth;
    // A changed base cannot reuse the original gain map. Reconstruct both
    // renditions for an explicit gain-map target unless the user opted out.
    if(gainmap && gain_target(o.target) && o.mode==Mode::process && o.gain_map.explicitly_set()) {
        require(o.gain_map_reconstruction!=GainMapReconstruction::off,
            "Cannot modify gain map when gain-map reconstruction is off");
        o.gain_map_reconstruction=GainMapReconstruction::full_image;
    }
    if(gainmap && gain_target(o.target) && o.mode==Mode::process &&
       o.gain_map_reconstruction==GainMapReconstruction::automatic &&
       (policy.force_render || limits.active() || post_limits.active() || has_geometry || has_saturation || o.sdr_tone_map))
        o.gain_map_reconstruction=GainMapReconstruction::full_image;
    q.gain_map_reconstruction=static_cast<int>(o.gain_map_reconstruction);
    const bool full_gainmap=gainmap&&o.gain_map_reconstruction==GainMapReconstruction::full_image;
    if(full_gainmap)require(o.mode==Mode::process,"Full gain-map reconstruction requires Process pixels mode");
    const bool base_only=gainmap&&!full_gainmap&&sdr_target;
    const bool mpcvr=o.sdr_tone_mapper==SdrToneMapper::mpcvr;
    const bool tonal_controls=!mpcvr&&(o.sdr_tone_mapper==SdrToneMapper::skiv_manual||!skiv_tone_mapper(o.sdr_tone_mapper));
    const std::array<float,3> zones=tonal_controls?std::array<float,3>{
        o.sdr_shadows,o.sdr_midtones,o.sdr_highlights}:std::array<float,3>{};
    const bool tonal_edits=o.sdr_tone_map&&zones!=std::array<float,3>{};
    if(gainmap&&!full_gainmap) {
        const bool source_target=sdr_target||o.target==Target::jpeg_gainmap||o.target==Target::avif_gainmap||
            (o.jpeg_transcoding&&format==0&&o.target==Target::jxl_gainmap);
        // Off/Auto can edit the stored SDR base, but rebuilding a gain map
        // or producing an HDR target requires the complete reconstruction.
        require(source_target&&(base_only||(!o.exposure&&!has_saturation&&!limits.active()&&!post_limits.active()&&!has_geometry&&!policy.force_render&&!o.sdr_tone_map)),
            "Select Full gain-map reconstruction for HDR output or pixel processing that retains the gain map");
    }
    Result result;
    // Match each source to the shared canvas independently. HDR elsewhere in
    // an SDR animation does not require linearizing a compatible SDR raster.
    if(direct_frame&&!o.exposure&&!has_saturation&&!has_geometry&&!tonal_edits&&!source_hdr&&!gainmap&&(format==0||format==6)) {
        load_regular();
        const int orient=int(regular->orientation);
        const auto w=orient>=5?regular->height:regular->width;
        const auto h=orient>=5?regular->width:regular->height;
        if(orient>=1&&orient<=8&&w<=direct_frame->width&&h<=direct_frame->height&&
           !limits.would_resize(w,h)&&!post_limits.would_resize(w,h)&&
           regular->bits==8&&regular->channels==4&&regular->transfer==13&&
           regular->floating_pixels.empty()) {
            std::optional<RegularImage> copy;
            auto* raster_ptr=regular;
            if(keep_decoded&&decoded) {
                copy.emplace(*regular);
                raster_ptr=&*copy;
            }
            if(prepare_animation_rgb8(*raster_ptr,direct_frame->primaries,direct_frame->video||remove_alpha(o))) {
                orient_image(raster_ptr->pixels,raster_ptr->width,raster_ptr->height,orient);
                frame->width=w;frame->height=h;
                frame->primaries=direct_frame->primaries;
                frame->rgba8=std::move(raster_ptr->pixels);
                return result;
            }
        }
    }
    bool direct_sdr=false;
    if(!frame && o.mode==Mode::process && sdr_target && !o.exposure && !has_saturation && !limits.active() && !post_limits.active() && !has_geometry && !policy.force_render && !tonal_edits) {
        if(format==6&&!source_hdr) {
            load_regular();
            direct_sdr=!regular->hdr()&&regular->floating_pixels.empty()&&
                (!decoded||regular->transfer==13||!regular->icc.empty());
        } else direct_sdr=!decoded&&cache.integer_sdr;
    }
    if(direct_sdr && format==1 && o.target==Target::avif && cache.source.bits>q.avif_depth())direct_sdr=false;
    // Off/Auto export the stored base to SDR/source targets, retaining an
    // existing map in JPEG/AVIF. Full renders HDR before encoding any target.
    const bool direct_gainmap=gainmap && !full_gainmap && !o.exposure && !has_saturation && !limits.active() && !post_limits.active() && !has_geometry && !policy.force_render &&
        !(base_only&&tonal_edits);
    const bool direct_jxl=format==3 && (linear_jxl(o.target) || (o.mode==Mode::preserve && o.target==Target::jxl)) &&
        !o.exposure && !has_saturation && !limits.active() && !post_limits.active() && !has_geometry && !policy.force_render && (!convert_gamut(o) || o.mode==Mode::preserve) && cache.source.scrgb;
    if(o.mode==Mode::preserve && linear_jxl(o.target))require(format==4||direct_jxl,"Preserved linear HDR JXL requires a scRGB JXR source");
    if(o.target==Target::webp && o.mode==Mode::preserve && source_hdr && !base_only)
        throw std::runtime_error("WebP is SDR; use Process pixels mode for HDR input");
    if(o.mode==Mode::preserve && format==4)require(o.target==Target::jxl||linear_jxl(o.target),"JXR preservation requires linear JXL output");
    bool source_done=false;
    const bool jpeg_transcode_jxl=o.jpeg_transcoding && format==0 && (o.target==Target::jxl||o.target==Target::jxl_gainmap);
    const bool jxl_reconstruct_jpeg=format==3 && (o.target==Target::jpeg||o.target==Target::jpeg_gainmap);
    if(!frame&&(jpeg_transcode_jxl || (o.jpeg_transcoding && jxl_reconstruct_jpeg) || direct_gainmap || direct_sdr || direct_jxl || (o.mode==Mode::preserve && format!=4&&!full_gainmap))) {
        require(format==0||format==1||format==3||format==6||format==7,"Source preservation supports JPEG, AVIF, HEIC, JXL and regular raster images; use --mode process for RAW/JXR");
        int info[5]{};const int target=o.target==Target::jpeg||o.target==Target::jpeg_gainmap?0:(o.target==Target::jxl||o.target==Target::jxl_gainmap||direct_jxl)?1:o.target==Target::png?3:o.target==Target::webp?kWebpSourceTarget:2;
        int rc=0;
        if(jpeg_transcode_jxl) {
            if(gainmap||is_uhdr_image(const_cast<uint8_t*>(bytes.data()),static_cast<int>(bytes.size()))==1) {
                rc=transcode_jpeg_gain_map(bytes.data(),bytes.size(),path.c_str(),o.keep_exif,
                                           o.quality.preset==Preset::custom?o.quality.jxl_effort:0,
                                           o.quality.progressive,info,
                                           o.quality.jxl_progressive_dc,o.quality.jxl_progressive_ac,
                                           o.jpeg_transcoding_fallback);
                require(rc==1,"JPEG gain-map coefficient transcoding failed (codec "+std::to_string(rc)+")"+
                    (rc==-68?"; input JPEG may be corrupt, non-standard, or unsupported for lossless transcoding (try --jpeg-transcoding-fallback or disable --jpeg-transcoding to decode and re-encode)":""));
            } else {
                const auto parser=decode_jpeg(bytes.data(),bytes.size(),true);
                require(!parser.cmyk,"CMYK JPEG coefficient transcoding is unsupported; disable Lossless JPEG transcoding to preserve CMYK samples in JXL");
                info[0]=parser.width;info[1]=parser.height;info[3]=13;
                if(parser.orientation>=5)std::swap(info[0],info[1]);
                rc=transcode_jpeg(bytes.data(),bytes.size(),path.c_str(),o.keep_exif,
                                  o.quality.preset==Preset::custom?o.quality.jxl_effort:0,
                                  o.quality.progressive,nullptr,
                                  o.quality.jxl_progressive_dc,o.quality.jxl_progressive_ac,
                                  o.jpeg_transcoding_fallback);
                require(rc==0,"JPEG coefficient transcoding failed (codec "+std::to_string(rc)+")"+
                    (rc==-68?"; input JPEG may be corrupt, non-standard, or unsupported for lossless transcoding (try --jpeg-transcoding-fallback or disable --jpeg-transcoding to decode and re-encode)":""));
                rc=1;
            }
        } else if(jxl_reconstruct_jpeg) {
            rc=reconstruct_jxl_to_jpeg(bytes.data(),bytes.size(),path.c_str(),q,o.keep_exif,info);
            if(o.jpeg_transcoding) {
                require(rc!=-100,"JXL has no JPEG bitstream reconstruction data (jbrd); cannot losslessly reconstruct JPEG");
                require(rc==1,"JXL to JPEG reconstruction failed (codec "+std::to_string(rc)+")");
            } else if(rc==-100) {
                rc=0;
            } else {
                require(rc==1,"JXL to JPEG reconstruction failed (codec "+std::to_string(rc)+")");
            }
        }
        if(rc==0) {
            if(format==6) {
                load_regular();
                if(o.target==Target::webp)require(!regular->hdr(),"WebP is SDR; use Process pixels mode for HDR input");
                require(regular->floating_pixels.empty(),"Floating-point HDR input requires Process pixels mode");
                if(o.keep_exif&&regular->format=="TIFF")regular->exif=portable_source_exif(bytes.data(),bytes.size(),regular->width,regular->height,regular->orientation);
                std::optional<RegularImage> copy;
                auto* raster_ptr=regular;
                if(direct_sdr && requested_has_resize && regular->orientation!=1) {
                    if(keep_decoded&&decoded) {
                        copy.emplace(*regular);
                        raster_ptr=&*copy;
                    }
                    // Keep processed resize orientation semantics even for a
                    // no-op limit. Rotate integer samples without losing ICC.
                    orient_image(raster_ptr->pixels,raster_ptr->width,raster_ptr->height,raster_ptr->orientation,
                                 raster_ptr->channels*(raster_ptr->bits>8?2u:1u));
                    raster_ptr->orientation=1;
                    prepare_export_exif(raster_ptr->exif,raster_ptr->width,raster_ptr->height);
                }
                rc=convert_regular_source(*raster_ptr,target,path.c_str(),q,o.keep_exif,info);
            } else rc=convert_source(bytes.data(),bytes.size(),format,target,path.c_str(),q,o.keep_exif,info);
            // Try the integer/source path first: opaque images need no color
            // processing. Only actual transparency requires linear compositing.
            const bool flatten=rc==-97&&q.remove_alpha;
            if(flatten&&gainmap&&!base_only)throw std::runtime_error("Select Full gain-map reconstruction to remove alpha from a transparent gain-map source");
            const bool webp_render=o.target==Target::webp&&o.mode==Mode::process;
            if(rc==0&&o.target==Target::webp&&!webp_render)
                throw std::runtime_error("WebP cannot preserve this source color encoding; use Process pixels mode");
            require(rc>0 || (rc==0&&(direct_sdr||webp_render)) || flatten,"Source conversion unavailable or failed (codec "+std::to_string(rc)+"); no pixel-processing fallback was used");
        }
        if(rc>0) {
            source_done=true;
            result.width=info[0];result.height=info[1];result.gainmap=info[2];result.transfer=info[3];
            if(direct_sdr) {
                // Source-preserving exports can carry orientation structurally. Report
                // display dimensions, as the processed path does after rotation.
                if(regular) {
                    result.width=regular->width;result.height=regular->height;
                    if(regular->orientation>=5)std::swap(result.width,result.height);
                } else {result.width=cache.source.width;result.height=cache.source.height;}
            }
            if(o.target==Target::jpeg_gainmap||o.target==Target::avif_gainmap||o.target==Target::jxl_gainmap)require(result.gainmap,"Source has no transferable gain map; use --mode process to generate one");
            result.encoding=direct_sdr?"sdr":direct_jxl?"linear":result.gainmap?"gainmap":result.transfer==16?"pq":result.transfer==18?"hlg":"source";
            if(source==ColorPrimaries::custom) {
                // Some integer paths (e.g. CMYK JPEG to RGB) convert even
                // without a linear render. Check before publishing the file.
                result.color_fallback=inspect(stage->file).source_primaries!=ColorPrimaries::custom;
                require(!policy.strict || !result.color_fallback,"Cannot retain the custom color profile in this output");
            }
        }
    }
    if(!source_done) {
        if(source==ColorPrimaries::custom) {
            require(!policy.strict,"Cannot preserve the custom source gamut when rendering pixels. Use auto or select an output gamut");
            result.color_fallback=!policy.force_render;
        }
        bool streamed=false;
        const bool single_use_hint = decoded ? !keep_decoded : !cache.reuse_render;
        const bool stream_direct_target =
            o.target == Target::jxl_pq || o.target == Target::jxl_hlg || o.target == Target::jxl ||
            o.target == Target::avif || o.target == Target::avif_pq || o.target == Target::avif_hlg ||
            o.target == Target::png || o.target == Target::png_hdr || o.target == Target::png_hlg;
        const bool is_avif_target =
            o.target == Target::avif || o.target == Target::avif_pq ||
            o.target == Target::avif_hlg || o.target == Target::avif_gainmap;
        const bool tiny_dct_jpeg =
            !gainmap && format == 0 && limits.is_pure_max_edge() && limits.max_width <= 2048 &&
            !o.exposure && !has_saturation && !has_geometry && !post_limits.active();
        const bool can_stream_source =
            (full_gainmap && (format == 0 || format == 1 || format == 3 || format == 7)) ||
            (!gainmap && (format == 0 || format == 7) && !regular && !tiny_dct_jpeg);
        const bool cache_reusable = cache.ready && processing_key(cache.previous, format) == processing_key(o, format);
        const bool keep_heif = cache.reuse_render || cache.keep_shared_heif;
        const bool share_heif_stream = !frame && !decoded && (keep_heif || cache.shared_heif != nullptr) &&
            format == 7 && !regular && !o.sdr_tone_map && !cache.ready && !cache.scrgb &&
            ((gain_target(o.target) && full_gainmap && !limits.active() && !post_limits.active() && !has_geometry) ||
             stream_direct_target);
        const bool can_stream_pipeline = !frame && !cache_reusable && (single_use_hint || share_heif_stream) &&
            can_stream_source && !o.sdr_tone_map &&
            ((gain_target(o.target) && full_gainmap && !limits.active() && !post_limits.active() && !has_geometry) ||
             (stream_direct_target && !cache.scrgb));
        if(can_stream_pipeline) {
            const bool is_gm_stream = gain_target(o.target);
            const bool is_regular_jpeg = !full_gainmap && format == 0;
            const unsigned rot_orient = rotate_degrees_to_orientation(o.rotate_degrees);
            const bool flip_h = o.flip == FlipMode::horizontal || o.flip == FlipMode::both;
            const bool flip_v = o.flip == FlipMode::vertical || o.flip == FlipMode::both;
            const unsigned flip_orient = flip_mode_to_orientation(flip_h, flip_v);
            const int orient = (format == 7) ? 1 : source_orientation(bytes.data(), bytes.size(), format, nullptr);
            const unsigned effective_orient = is_gm_stream
                ? unsigned(orient)
                : compose_orientation(compose_orientation(unsigned(orient), rot_orient), flip_orient);
            const unsigned gm_scale = q.gain_map_scale();
            const bool allow_orient = (orient >= 1 && orient <= 8) && (
                !is_gm_stream || (orient == 1) ||
                (gm_scale == 1 || (cache.source.width > 0 && cache.source.height > 0 &&
                                   cache.source.width % gm_scale == 0 && cache.source.height % gm_scale == 0)));
            if(allow_orient) {
                if(cache.ready) cache.discard_render();
                std::unique_ptr<avifImage, decltype(&avifImageDestroy)> owned_image(nullptr, avifImageDestroy);
                std::unique_ptr<avifDecoder, decltype(&avifDecoderDestroy)> owned_decoder(nullptr, avifDecoderDestroy);
                avifImage* stream_img = nullptr;
                std::vector<float> gain_codes;
                std::vector<uint8_t> stream_exif;
                GainMapStripReconstructor recon;
                JpegStripDecoder jpeg_strip;
                bool source_ready = false;
                bool opened = false;
                const bool use_shared_heif = share_heif_stream && format == 7;
                if(is_regular_jpeg) {
                    if(jpeg_strip.init(bytes.data(), bytes.size(), o.keep_exif ? &stream_exif : nullptr)) {
                        if(o.keep_exif && !stream_exif.empty()) normalize_exif(stream_exif);
                        source_ready = true;
                    }
                } else if(format == 7) {
                    if(use_shared_heif) {
                        if(!cache.shared_heif || (full_gainmap && !cache.shared_heif_gain_loaded)) {
                            cache.shared_heif = decode_heif_avif(bytes.data(), bytes.size(), 0, nullptr, nullptr, full_gainmap ? &cache.shared_heif_gain_codes : nullptr);
                            cache.shared_heif_gain_loaded = full_gainmap;
                            cache.shared_heif_exif.clear();
                            if(cache.shared_heif && cache.shared_heif->exif.size)
                                cache.shared_heif_exif.assign(cache.shared_heif->exif.data, cache.shared_heif->exif.data + cache.shared_heif->exif.size);
                        }
                        stream_img = cache.shared_heif.get();
                        if(stream_img) {
                            if(o.keep_exif) stream_exif = cache.shared_heif_exif;
                            if(!full_gainmap && !stream_img->gainMap) source_ready = recon.init_plain(stream_img);
                            else opened = true;
                        }
                    } else {
                        owned_image = decode_heif_avif(bytes.data(), bytes.size(), 0, nullptr, nullptr, full_gainmap ? &gain_codes : nullptr);
                        stream_img = owned_image.get();
                        if(stream_img) {
                            if(o.keep_exif && stream_img->exif.size)
                                stream_exif.assign(stream_img->exif.data, stream_img->exif.data + stream_img->exif.size);
                            if(!full_gainmap && !stream_img->gainMap) source_ready = recon.init_plain(stream_img);
                            else opened = true;
                        }
                    }
                } else if(format == 0) {
                    if(recon.init_jpeg(bytes.data(), bytes.size(), o.keep_exif ? &stream_exif : nullptr)) {
                        if(o.keep_exif && !stream_exif.empty()) normalize_exif(stream_exif);
                        source_ready = true;
                    } else {
                        owned_image = decode_jpeg_gain_map(bytes.data(), bytes.size(), 0);
                        stream_img = owned_image.get();
                        if(stream_img) {
                            if(o.keep_exif && stream_img->exif.size) {
                                stream_exif.assign(stream_img->exif.data, stream_img->exif.data + stream_img->exif.size);
                                normalize_exif(stream_exif);
                            }
                            opened = true;
                        }
                    }
                } else if(format == 3) {
                    if(recon.init_jxl(bytes.data(), bytes.size(), o.keep_exif ? &stream_exif : nullptr)) {
                        if(o.keep_exif && !stream_exif.empty()) normalize_exif(stream_exif);
                        source_ready = true;
                    }
                } else if(format == 1) {
                    owned_decoder.reset(avifDecoderCreate());
                    if(owned_decoder) {
                        auto* dec = owned_decoder.get();
                        dec->imageSizeLimit = AVIF_DEFAULT_IMAGE_SIZE_LIMIT;
                        dec->imageDimensionLimit = 0;
                        dec->ignoreExif = o.keep_exif ? AVIF_FALSE : AVIF_TRUE;
                        dec->ignoreXMP = AVIF_TRUE;
                        dec->imageContentToDecode = AVIF_IMAGE_CONTENT_ALL;
                        dec->maxThreads = 1;
                        if(avifDecoderSetIOMemory(dec, bytes.data(), bytes.size()) == AVIF_RESULT_OK) {
                            auto parsed = avifDecoderParse(dec);
                            if(parsed != AVIF_RESULT_OK && o.keep_exif) {
                                dec->ignoreExif = AVIF_TRUE;
                                parsed = avifDecoderParse(dec);
                            }
                            if(parsed == AVIF_RESULT_OK && avifDecoderNextImage(dec) == AVIF_RESULT_OK && dec->image) {
                                stream_img = dec->image;
                                if(o.keep_exif && stream_img->exif.data && stream_img->exif.size <= 1024 * 1024) {
                                    size_t offset = 0;
                                    if(avifGetExifTiffHeaderOffset(stream_img->exif.data, stream_img->exif.size, &offset) == AVIF_RESULT_OK &&
                                       offset < stream_img->exif.size) {
                                        stream_exif.assign(stream_img->exif.data + offset, stream_img->exif.data + stream_img->exif.size);
                                        normalize_exif(stream_exif);
                                    }
                                }
                                opened = true;
                            }
                        }
                    }
                }
                if(!is_regular_jpeg && !source_ready && opened && stream_img) {
                    const auto& gc = use_shared_heif ? cache.shared_heif_gain_codes : gain_codes;
                    source_ready = recon.init(stream_img, gc.empty() ? nullptr : &gc, !keep_heif);
                }
                if(source_ready) {
                    const unsigned full_sw = is_regular_jpeg ? jpeg_strip.width() : recon.width();
                    const unsigned full_sh = is_regular_jpeg ? jpeg_strip.height() : recon.height();
                    unsigned src_x = 0, src_y = 0, src_w = full_sw, src_h = full_sh;
                    if(o.crop.active()) {
                        const unsigned exif_w = (orient >= 5) ? full_sh : full_sw;
                        const unsigned exif_h = (orient >= 5) ? full_sw : full_sh;
                        if(!o.crop.width || !o.crop.height || o.crop.x >= exif_w || o.crop.y >= exif_h ||
                           o.crop.width > exif_w - o.crop.x || o.crop.height > exif_h - o.crop.y) {
                            throw std::invalid_argument(
                                "Crop rectangle " + std::to_string(o.crop.width) + "x" + std::to_string(o.crop.height) +
                                "+" + std::to_string(o.crop.x) + "+" + std::to_string(o.crop.y) +
                                " exceeds image bounds " + std::to_string(exif_w) + "x" + std::to_string(exif_h));
                        }
                        switch(orient) {
                        case 1: src_x = o.crop.x; src_y = o.crop.y; src_w = o.crop.width; src_h = o.crop.height; break;
                        case 2: src_x = full_sw - o.crop.x - o.crop.width; src_y = o.crop.y; src_w = o.crop.width; src_h = o.crop.height; break;
                        case 3: src_x = full_sw - o.crop.x - o.crop.width; src_y = full_sh - o.crop.y - o.crop.height; src_w = o.crop.width; src_h = o.crop.height; break;
                        case 4: src_x = o.crop.x; src_y = full_sh - o.crop.y - o.crop.height; src_w = o.crop.width; src_h = o.crop.height; break;
                        case 5: src_x = o.crop.y; src_y = o.crop.x; src_w = o.crop.height; src_h = o.crop.width; break;
                        case 6: src_x = o.crop.y; src_y = full_sh - o.crop.x - o.crop.width; src_w = o.crop.height; src_h = o.crop.width; break;
                        case 7: src_x = full_sw - o.crop.y - o.crop.height; src_y = full_sh - o.crop.x - o.crop.width; src_w = o.crop.height; src_h = o.crop.width; break;
                        case 8: src_x = full_sw - o.crop.y - o.crop.height; src_y = o.crop.x; src_w = o.crop.height; src_h = o.crop.width; break;
                        }
                    }
                    const unsigned disp_w0 = (effective_orient >= 5) ? src_h : src_w;
                    const unsigned disp_h0 = (effective_orient >= 5) ? src_w : src_h;
                    auto [out_w, out_h] = limits.active() ? limits.fit(disp_w0, disp_h0) : std::pair<unsigned, unsigned>{disp_w0, disp_h0};
                    if(post_limits.active()) {
                        std::tie(out_w, out_h) = post_limits.fit(out_w, out_h);
                    }
                    const unsigned pre_w = (effective_orient >= 5) ? out_h : out_w;
                    const unsigned pre_h = (effective_orient >= 5) ? out_w : out_h;
                    const bool do_resize = (pre_w != src_w || pre_h != src_h);
                    const bool avif_orient_ok = [&]() {
                        if(!is_avif_target || effective_orient == 1) return true;
                        const auto fmt = avif_pixel_format(q.avif_chroma);
                        if(fmt == AVIF_PIXEL_FORMAT_YUV422 && effective_orient >= 5) return false;
                        if(fmt == AVIF_PIXEL_FORMAT_YUV420 && ((pre_w & 1u) || (pre_h & 1u))) return false;
                        return true;
                    }();
                    const bool scale_ok = (!is_gm_stream || (orient == 1) || (gm_scale == 1) || (full_sw % gm_scale == 0 && full_sh % gm_scale == 0)) && avif_orient_ok;
                    if(scale_ok) {
                        const uhdr_color_gamut_t src_gamut = is_regular_jpeg ? jpeg_strip.gamut() : recon.gamut();
                        const uhdr_color_gamut_t out_gamut = policy.destination.value_or(src_gamut);
                        q.source_bits = (full_gainmap || policy.hdr_precision) ? 32u : cache.source.bits;
                        q.analysis = nullptr;
                        std::vector<uint8_t> output_exif;
                        if(o.keep_exif) {
                            output_exif = std::move(stream_exif);
                            prepare_export_exif(output_exif, out_w, out_h);
                            q.exif = output_exif.data();
                            q.exif_size = output_exif.size();
                        } else {
                            q.exif = nullptr;
                            q.exif_size = 0;
                        }
                        const bool do_exposure = o.exposure != 0.f;
                        const float exp_mult = do_exposure ? std::exp2(o.exposure) : 1.f;
                        const bool do_rematrix = policy.destination.has_value();
                        const bool do_flatten = remove_alpha(o);
                        const float bg = white_background(o) ? 1.f : 0.f;
                        const bool do_crop = (src_x != 0 || src_y != 0 || src_w != full_sw || src_h != full_sh);
                        const auto apply_pre_resize = [&](std::vector<float>& strip) {
                            if(do_exposure) {
                                for(size_t i = 0; i < strip.size(); ++i) if(i % 4 != 3) strip[i] *= exp_mult;
                            }
                            if(has_saturation) {
                                apply_saturation_f32(strip, src_gamut, o.saturation);
                            }
                        };
                        const auto apply_post_resize = [&](std::vector<float>& strip) {
                            if(do_rematrix) {
                                output_color::rematrix(strip, src_gamut, *policy.destination, policy.clamp);
                            }
                            if(do_flatten) {
                                for(size_t i = 0; i < strip.size(); i += 4) {
                                    const float a = std::isfinite(strip[i + 3]) ? std::clamp(strip[i + 3], 0.f, 1.f) : 0.f;
                                    for(unsigned c = 0; c < 3; ++c) strip[i + c] = (a > 0.f ? strip[i + c] * a : 0.f) + bg * (1.f - a);
                                    strip[i + 3] = 1.f;
                                }
                            }
                        };
                        const auto process_strip = [&](std::vector<float>& strip) {
                            apply_pre_resize(strip);
                            apply_post_resize(strip);
                        };
                        std::vector<float> crop_raw;
                        const auto read_cropped_pre = [&](unsigned cy0, unsigned crows, std::vector<float>& out) {
                            std::vector<float>& dst = do_crop ? crop_raw : out;
                            const bool ok = is_regular_jpeg
                                ? jpeg_strip.read_strip(src_y + cy0, crows, dst)
                                : recon.reconstruct_strip(src_y + cy0, crows, dst, nullptr);
                            if(!ok) return false;
                            if(do_crop) {
                                out.resize(size_t(src_w) * crows * 4);
                                for(unsigned r = 0; r < crows; ++r) {
                                    std::copy_n(crop_raw.data() + (size_t(r) * full_sw + src_x) * 4,
                                                size_t(src_w) * 4,
                                                out.data() + size_t(r) * src_w * 4);
                                }
                            }
                            apply_pre_resize(out);
                            return true;
                        };
                        StreamingAreaResizer resizer(src_w, src_h, pre_w, pre_h);
                        const auto read_pipeline_strip = [&](unsigned y0, unsigned rows, std::vector<float>& out_strip) {
                            const bool ok = do_resize
                                ? resizer.read_strip(y0, rows, out_strip, read_cropped_pre)
                                : read_cropped_pre(y0, rows, out_strip);
                            if(!ok) return false;
                            apply_post_resize(out_strip);
                            return true;
                        };
                        const auto read_strip = [&](unsigned y0, unsigned rows, std::vector<float>& hdr_strip, std::vector<float>* sdr_strip) {
                            if(!recon.reconstruct_strip(y0, rows, hdr_strip, sdr_strip)) return false;
                            process_strip(hdr_strip);
                            if(sdr_strip) process_strip(*sdr_strip);
                            return true;
                        };
                        const auto release_source = [&] {
                            if(!use_shared_heif) {
                                owned_image.reset();
                                owned_decoder.reset();
                                std::vector<float>().swap(gain_codes);
                            } else if(!keep_heif) {
                                cache.discard_shared_heif();
                            }
                        };
                        const auto release_pipeline_source = [&] {
                            std::vector<float>().swap(crop_raw);
                            resizer = StreamingAreaResizer(0, 0, 0, 0);
                            recon = GainMapStripReconstructor{};
                            jpeg_strip = JpegStripDecoder{};
                            release_source();
                        };
                        const bool src_opaque = (format == 0) || recon.is_opaque();
                        if(o.target == Target::jxl_pq || o.target == Target::jxl_hlg) {
                            const int rc = encode_jxl_hdr_streaming(
                                pre_w, pre_h, out_gamut, path.c_str(), q,
                                o.target == Target::jxl_pq, o.target == Target::jxl_hlg,
                                read_pipeline_strip, release_pipeline_source, src_opaque, effective_orient);
                            require(rc == 0, "Image encode failed (codec " + std::to_string(rc) + ")");
                            result.width = out_w;
                            result.height = out_h;
                            result.gainmap = false;
                            result.transfer = o.target == Target::jxl_hlg ? 18 : 16;
                            result.encoding = o.target == Target::jxl_hlg ? "hlg" : "pq";
                            streamed = true;
                        } else if(o.target == Target::jxl) {
                            const int rc = encode_jxl_sdr_streaming(
                                pre_w, pre_h, out_gamut, path.c_str(), q,
                                read_pipeline_strip, release_pipeline_source, src_opaque, effective_orient);
                            require(rc == 0, "Image encode failed (codec " + std::to_string(rc) + ")");
                            result.width = out_w;
                            result.height = out_h;
                            result.gainmap = false;
                            result.transfer = 0;
                            result.encoding = "sdr";
                            streamed = true;
                        } else if(o.target == Target::avif || o.target == Target::avif_pq || o.target == Target::avif_hlg) {
                            const int avif_mode = o.target == Target::avif_pq ? 1 : o.target == Target::avif_hlg ? 3 : 0;
                            const int rc = encode_avif_streaming(
                                pre_w, pre_h, out_gamut, avif_mode, path.c_str(), q,
                                read_pipeline_strip, release_pipeline_source, src_opaque, effective_orient);
                            require(rc == 0, "Image encode failed (codec " + std::to_string(rc) + ")");
                            result.width = out_w;
                            result.height = out_h;
                            result.gainmap = false;
                            result.transfer = o.target == Target::avif_hlg ? 18 : o.target == Target::avif_pq ? 16 : 0;
                            result.encoding = result.transfer == 18 ? "hlg" : result.transfer == 16 ? "pq" : "sdr";
                            streamed = true;
                        } else if(o.target == Target::png || o.target == Target::png_hdr || o.target == Target::png_hlg) {
                            const int transfer = o.target == Target::png_hlg ? 18 : o.target == Target::png_hdr ? 16 : 13;
                            const int rc = encode_png_streaming(
                                pre_w, pre_h, out_gamut, transfer, int(q.png_depth(q.source_bits)), path.c_str(), q,
                                read_pipeline_strip, release_pipeline_source, src_opaque, effective_orient);
                            require(rc == 0, "Image encode failed (codec " + std::to_string(rc) + ")");
                            result.width = out_w;
                            result.height = out_h;
                            result.gainmap = false;
                            result.transfer = transfer == 13 ? 0 : transfer;
                            result.encoding = transfer == 18 ? "hlg" : transfer == 16 ? "pq" : "sdr";
                            streamed = true;
                        } else {
                            const int rc = o.target == Target::jxl_gainmap
                                ? encode_jxl_gain_map_streaming(full_sw, full_sh, out_gamut, path.c_str(), q, read_strip, release_source, src_opaque, unsigned(orient))
                                : o.target == Target::jpeg_gainmap
                                    ? encode_jpeg_gain_map_streaming(full_sw, full_sh, out_gamut, path.c_str(), q, read_strip, release_source, unsigned(orient))
                                    : encode_avif_gain_map_streaming(full_sw, full_sh, out_gamut, path.c_str(), q, read_strip, release_source, src_opaque, unsigned(orient));
                            require(rc == 0, "Image encode failed (codec " + std::to_string(rc) + ")");
                            result.width = out_w;
                            result.height = out_h;
                            result.gainmap = true;
                            result.transfer = 0;
                            result.encoding = "gainmap";
                            streamed = true;
                        }
                    }
                }
            }
        }
        if(!streamed) {
        auto& linear=cache.linear;auto& sdr_base=cache.sdr_base;auto& exif=cache.exif;
        auto& w=cache.w;auto& h=cache.h;auto& gamut=cache.gamut;
        // Only gain-map encoders consume the paired SDR rendition. A later
        // request for that plane must rebuild a render decoded without it.
        // Likewise, enabling EXIF after a decode that skipped EXIF must reload it;
        // disabling EXIF reuses the cached pixels directly.
        const bool need_base=full_gainmap&&gain_target(o.target);
        if(!cache.ready || (o.keep_exif&&!cache.exif_loaded) || (need_base&&sdr_base.empty()) || cache.destination!=policy.destination || processing_key(cache.previous,format)!=processing_key(o,format)) {
            cache.discard_render();
            struct DiscardIncomplete {
                Impl& cache;
                ~DiscardIncomplete(){if(!cache.ready)cache.discard_render();}
            } cleanup{cache};
            cache.scrgb=false;w=h=0;gamut=UHDR_CG_BT_709;
            auto* paired_base=need_base?&sdr_base:nullptr;
            bool hdr=false;int gain=0,transfer=0,rc=0;unsigned raster_orientation=1;
            // Exposure must precede filtering. Paired gain-map planes must stay aligned.
            // Use decoder-side max_edge fast paths only for pure symmetric max-edge limits;
            // asymmetric WxH and max-resolution resize once in linear light after orientation.
            const unsigned pure_max_edge=!has_geometry&&limits.is_pure_max_edge()?limits.max_width:0;
            const unsigned resize_edge=o.exposure||has_saturation||gainmap?0:pure_max_edge;
            if(base_only)rc=decode_gain_map_base_f32(bytes.data(),bytes.size(),format,linear,w,h,&gamut,o.keep_exif?&exif:nullptr);
            else if(resize_edge && !regular && (format==0||format==6)) {
                auto metadata=decode_raster_for_resize(bytes.data(),bytes.size(),format==0,resize_edge,linear,w,h,gamut);
                raster_orientation=metadata.orientation;
                if(o.keep_exif)exif=metadata.format=="TIFF"?
                    portable_source_exif(bytes.data(),bytes.size(),metadata.width,metadata.height,metadata.orientation):
                    std::move(metadata.exif);
            }
            else if(format==0) {
                if(regular) {
                    w=regular->width;h=regular->height;
                    regular_to_linear(*regular,linear,gamut);
                } else jpeg_linear(bytes,linear,w,h,gamut,hdr,pure_max_edge,paired_base);
            }
            else if(format==1)rc=decode_avif_to_linear_f32(bytes.data(),bytes.size(),linear,w,h,&gain,&transfer,&gamut,o.keep_exif?&exif:nullptr,paired_base,resize_edge);
            else if(format==7)rc=decode_heif_to_linear_f32(bytes.data(),bytes.size(),linear,w,h,&gamut,o.keep_exif?&exif:nullptr,paired_base,resize_edge);
            else if(format==3)rc=decode_jxl_to_linear_f32(bytes.data(),bytes.size(),linear,w,h,&gamut,&hdr,&transfer,(cache.source.scrgb?convert_gamut(o):(o.extended_bt2020&&!o.srgb_clamp)),o.keep_exif?&exif:nullptr,paired_base,resize_edge);
            else if(format==4) {
                if(!policy.force_render && (linear_jxl(o.target) || (o.mode==Mode::preserve && o.target==Target::jxl)) && !o.exposure && !has_saturation && !limits.active() && !has_geometry && (!convert_gamut(o) || o.mode==Mode::preserve))
                    cache.scrgb=decode_jxr_scrgb(bytes.data(),bytes.size(),linear,w,h,cache.half_jxr);
                require(o.mode!=Mode::preserve || cache.scrgb,"JXR source is not preservable scRGB; use --mode process");
                if(!cache.scrgb)rc=decode_jxr_f32(bytes.data(),bytes.size(),linear,w,h,&gamut,convert_gamut(o),resize_edge);
            }
            else if(format==6) {
                load_regular();
                auto& raster=*regular;
                w=raster.width;h=raster.height;raster_orientation=raster.orientation;
                if(o.keep_exif)exif=raster.format=="TIFF"?portable_source_exif(bytes.data(),bytes.size(),w,h,raster.orientation):raster.exif;
                if(decoded&&decoded->linear_gamut) {
                    if(keep_decoded)linear=raster.floating_pixels;
                    else linear=std::move(raster.floating_pixels);
                    gamut=*decoded->linear_gamut;
                } else if(keep_decoded&&decoded) {
                    regular_to_linear(raster,linear,gamut);
                } else regular_to_linear(std::move(raster),linear,gamut);
            }
            else {
                int cg=0;const bool previous=paired_sdr;paired_sdr=gain_target(o.target);
                struct Reset{bool value;~Reset(){paired_sdr=value;}} reset{previous};
                std::vector<float> raw_sdr;
                rc=decode_raw_f32(bytes.data(),bytes.size(),o.raw,hdr_target(o.target),pure_max_edge,linear,raw_sdr,w,h,cg);
                if(!raw_sdr.empty()) {
                    sdr_base.resize(raw_sdr.size());
                    hdr_parallel_pixels(raw_sdr.size()/4,hdr_pixel_jobs(raw_sdr.size()/4),[&](size_t begin,size_t end,unsigned){
                        for(size_t i=begin*4;i<end*4;++i)sdr_base[i]=float_to_half(raw_sdr[i]);
                    });
                    std::vector<float>().swap(raw_sdr);
                }
                gamut=cg==2?UHDR_CG_BT_2100:cg==1?UHDR_CG_DISPLAY_P3:UHDR_CG_BT_709;
            }
            // The owned raster is no longer needed once the linear pixels exist.
            raster_storage.reset();
            require(rc==0&&w&&h&&fits_working_image(w,h)&&
                    linear.size()==size_t(w)*h*4,
                    "Image decode failed (codec "+std::to_string(rc)+")");
            if(o.keep_exif&&(format==4||format==5))exif=portable_source_exif(bytes.data(),bytes.size(),w,h);
            const int orient=format==7?1:format==6?int(raster_orientation):source_orientation(bytes.data(),bytes.size(),format,format==0&&o.keep_exif?&exif:nullptr);
            require(orient>=1&&orient<=8,"Unsupported image orientation/crop");
            const unsigned rot_orient=rotate_degrees_to_orientation(o.rotate_degrees);
            const bool flip_h=o.flip==FlipMode::horizontal||o.flip==FlipMode::both;
            const bool flip_v=o.flip==FlipMode::vertical||o.flip==FlipMode::both;
            const unsigned flip_orient=flip_mode_to_orientation(flip_h,flip_v);
            if(!o.crop.active()) {
                const unsigned effective=compose_orientation(compose_orientation(unsigned(orient),rot_orient),flip_orient);
                if(effective!=1) {
                    auto baseWidth=w,baseHeight=h;
                    orient_image(linear,w,h,effective);
                    orient_image(sdr_base,baseWidth,baseHeight,effective);
                }
            } else {
                if(orient!=1) {
                    auto baseWidth=w,baseHeight=h;
                    orient_image(linear,w,h,orient);
                    orient_image(sdr_base,baseWidth,baseHeight,orient);
                }
                {
                    auto baseWidth=w,baseHeight=h;
                    crop_image(linear,w,h,o.crop.x,o.crop.y,o.crop.width,o.crop.height);
                    crop_image(sdr_base,baseWidth,baseHeight,o.crop.x,o.crop.y,o.crop.width,o.crop.height);
                }
                const unsigned post_orient=compose_orientation(rot_orient,flip_orient);
                if(post_orient!=1) {
                    auto baseWidth=w,baseHeight=h;
                    orient_image(linear,w,h,post_orient);
                    orient_image(sdr_base,baseWidth,baseHeight,post_orient);
                }
            }
            normalize_exif(exif);
            // RAW exposure belongs before its camera look, tone controls and
            // HDR boost; applying the global EV here would edit the render again.
            if(format!=5&&o.exposure) {
                const float multiplier=std::exp2(o.exposure);
                for(size_t i=0;i<linear.size();++i)if(i%4!=3)linear[i]*=multiplier;
                for(size_t i=0;i<sdr_base.size();++i)if(i%4!=3)sdr_base[i]=float_to_half(half_to_float(sdr_base[i])*multiplier);
            }
            if(has_saturation) {
                apply_saturation_f32(linear, gamut, o.saturation);
                apply_saturation_f16(sdr_base, gamut, o.saturation);
            }
            if(limits.active() && (has_geometry || format!=5 || !limits.is_pure_max_edge())) {
                const auto [nw,nh]=limits.fit(w,h);
                if(nw!=w||nh!=h) {
                    unsigned sw=w,sh=h;
                    if(!sdr_base.empty())scale_rgba_f16_to(sdr_base,sw,sh,nw,nh);
                    scale_rgba_f32_to(linear,w,h,nw,nh);
                }
            }
            if(policy.destination && !cache.scrgb) {
                output_color::rematrix(linear,gamut,*policy.destination,policy.clamp);
                output_color::rematrix(sdr_base,gamut,*policy.destination,policy.clamp);
                gamut=*policy.destination;
            }
            if(remove_alpha(o)) {
                // Preserved scRGB JXR uses 80 nits per unit; other working
                // buffers use 203. Background white always represents 203 nits.
                const float background=white_background(o)?(cache.scrgb?kSdrWhiteNits/80.f:1.f):0.f;
                auto flatten=[&](std::vector<float>& pixels) {
                    for(size_t i=0;i<pixels.size();i+=4) {
                        const float a=std::isfinite(pixels[i+3])?std::clamp(pixels[i+3],0.f,1.f):0.f;
                        for(unsigned c=0;c<3;++c)pixels[i+c]=(a>0.f?pixels[i+c]*a:0.f)+background*(1.f-a);
                        pixels[i+3]=1.f;
                    }
                };
                auto flatten_f16=[&](std::vector<uint16_t>& pixels) {
                    const uint16_t one=float_to_half(1.f);
                    for(size_t i=0;i<pixels.size();i+=4) {
                        const float a_raw=half_to_float(pixels[i+3]);
                        const float a=std::isfinite(a_raw)?std::clamp(a_raw,0.f,1.f):0.f;
                        for(unsigned c=0;c<3;++c)pixels[i+c]=float_to_half((a>0.f?half_to_float(pixels[i+c])*a:0.f)+background*(1.f-a));
                        pixels[i+3]=one;
                    }
                };
                flatten(linear);flatten_f16(sdr_base);
            }
            cache.analysis.bind(linear.data(),size_t(w)*h,gamut);
            cache.exif_loaded=o.keep_exif;
            cache.previous=o;cache.destination=policy.destination;cache.ready=true;
        }
        // A reconstructed base + gain map has F32 precision, regardless of
        // either encoded plane's depth. Quantize it at the selected export depth.
        q.source_bits=full_gainmap||policy.hdr_precision||format==5?32:decoded?decoded->image.bits:cache.source.bits;
        q.analysis=&cache.analysis;
        const bool gain_output=gain_target(o.target);
        const bool single_use = decoded ? !keep_decoded : !cache.reuse_render;
        if(o.sdr_tone_map&&(sdr_target||gain_output)&&!cache.scrgb) {
            const float peak=cache.analysis.peak();
            if(mpcvr&&peak>1.f) {
                if(single_use)std::vector<uint16_t>().swap(cache.sdr_base);
                if(cache.mapped_sdr.empty()||cache.mapped_mapper!=o.sdr_tone_mapper) {
                    auto mapped=cache.copy_for_tone_mapping();
                    cache.mapped_sdr=tone_map_mpcvr_base(std::move(mapped),gamut,double(peak)*kSdrWhiteNits);
                    cache.mapped_mapper=o.sdr_tone_mapper;
                }
            } else if(peak>1.f||tonal_edits) {
                if(single_use)std::vector<uint16_t>().swap(cache.sdr_base);
                // The manual range is a ceiling. Fit a dimmer source to its
                // actual peak; only values above the ceiling are clipped.
                const float range=o.sdr_auto_hdr_range?peak*kSdrWhiteNits:
                    std::min(peak*kSdrWhiteNits,float(o.sdr_hdr_range_nits));
                if(cache.mapped_sdr.empty()||cache.mapped_shoulder!=o.sdr_shoulder||cache.mapped_range!=range||cache.mapped_mapper!=o.sdr_tone_mapper||cache.mapped_color_mapping!=o.sdr_color_mapping||cache.mapped_curve_mode!=o.sdr_curve_mode||cache.mapped_zones!=zones||cache.mapped_auto_range!=o.sdr_auto_hdr_range||cache.mapped_cap!=o.sdr_hdr_range_nits||cache.mapped_auto_curve!=o.sdr_auto_tone_curve||
                   cache.mapped_shoulder_gamma!=o.sdr_shoulder_gamma||cache.mapped_threshold!=o.sdr_auto_hdr_threshold||
                   cache.mapped_auto_shoulder!=o.sdr_auto_shoulder||
                   cache.mapped_abl!=o.sdr_threshold_abl_stops||
                   cache.mapped_auto_mode!=o.sdr_auto_tone_mode) {
                    const int cg=gamut==UHDR_CG_BT_2100?2:gamut==UHDR_CG_DISPLAY_P3?1:0;
                    cache.mapped_shoulder_gamma=o.sdr_shoulder_gamma;
                    cache.mapped_auto_mode=o.sdr_auto_tone_mode;
                    cache.mapped_threshold=o.sdr_auto_hdr_threshold;
                    cache.mapped_auto_shoulder=o.sdr_auto_shoulder;
                    cache.mapped_abl=o.sdr_threshold_abl_stops;
                    auto mapped=cache.copy_for_tone_mapping();
                    map_sdr_pixels_inplace(mapped,cg,range,o);
                    cache.mapped_sdr=std::move(mapped);
                    cache.mapped_shoulder=o.sdr_shoulder;cache.mapped_range=range;cache.mapped_mapper=o.sdr_tone_mapper;cache.mapped_color_mapping=o.sdr_color_mapping;cache.mapped_curve_mode=o.sdr_curve_mode;cache.mapped_zones=zones;cache.mapped_auto_range=o.sdr_auto_hdr_range;cache.mapped_cap=o.sdr_hdr_range_nits;cache.mapped_auto_curve=o.sdr_auto_tone_curve;
                }
            } else std::vector<float>().swap(cache.mapped_sdr);
        }
        unsigned out_w=w,out_h=h;
        const bool do_post_resize=post_limits.active();
        const auto [pw,ph]=do_post_resize?post_limits.fit(w,h):std::pair<unsigned,unsigned>{w,h};
        const bool post_resized=do_post_resize&&(pw!=w||ph!=h);
        if(post_resized){out_w=pw;out_h=ph;}
        if(frame) {
            frame->width=out_w;frame->height=out_h;
            frame->primaries=gamut==UHDR_CG_BT_2100?9:gamut==UHDR_CG_DISPLAY_P3?12:1;
            const bool use_mapped=sdr_target&&!cache.mapped_sdr.empty();
            if(keep_decoded) {
                frame->rgba=use_mapped?cache.mapped_sdr:linear;
            } else {
                frame->rgba=std::move(use_mapped?cache.mapped_sdr:linear);
                if(!use_mapped)cache.ready=false;
            }
            if(post_resized){unsigned fw=w,fh=h;scale_rgba_f32_to(frame->rgba,fw,fh,out_w,out_h);}
            return result;
        }
        std::vector<uint8_t> output_exif;
        if(o.keep_exif) {
            output_exif=exif;
            prepare_export_exif(output_exif,out_w,out_h);
            q.exif=output_exif.data();q.exif_size=output_exif.size();
        } else {
            q.exif=nullptr;q.exif_size=0;
        }
        const float* raw_linear=linear.data();
        const bool use_mapped_export=sdr_target&&o.sdr_tone_map&&!cache.mapped_sdr.empty();
        const bool use_mapped_base=gain_output&&o.sdr_tone_map&&!cache.mapped_sdr.empty();
        const float* raw_export=use_mapped_export?cache.mapped_sdr.data():raw_linear;
        const float* raw_base=use_mapped_base?cache.mapped_sdr.data():nullptr;
        const uint16_t* raw_base_f16=(!use_mapped_base&&!sdr_base.empty())?sdr_base.data():nullptr;
        // Scale copies after tone mapping so cached float32 linear/mapped_sdr remain intact.
        std::vector<float> post_linear,post_export,post_base;
        std::vector<uint16_t> post_base_f16;
        const float* linear_ptr=raw_linear;
        const float* export_pixels=raw_export;
        const float* export_base=raw_base;
        const uint16_t* export_base_f16=raw_base_f16;
        std::vector<uint16_t>* mutable_base_f16=nullptr;
        if(post_resized) {
            auto scale_copy=[&](const float* src,std::vector<float>& dst)->const float* {
                if(!src)return nullptr;
                scale_rgba_f32_to(src,w,h,out_w,out_h,dst);
                return dst.data();
            };
            const bool need_post_linear=cache.scrgb||scrgb_output(o)||o.target==Target::png_hdr||o.target==Target::png_hlg||
                o.target==Target::jxl_gainmap||o.target==Target::jxl_hlg||o.target==Target::avif_hlg||!sdr_target;
            if(need_post_linear)linear_ptr=scale_copy(raw_linear,post_linear);
            if(raw_export==raw_linear)export_pixels=linear_ptr;
            else export_pixels=scale_copy(raw_export,post_export);
            if(raw_base==raw_export)export_base=export_pixels;
            else if(raw_base==raw_linear)export_base=linear_ptr;
            else if(raw_base)export_base=scale_copy(raw_base,post_base);
            if(raw_base_f16) {
                scale_rgba_f16_to(raw_base_f16,w,h,out_w,out_h,post_base_f16);
                export_base_f16=post_base_f16.data();
                mutable_base_f16=&post_base_f16;
                q.release_sdr_base = [&post_base_f16] { std::vector<uint16_t>().swap(post_base_f16); };
            }
        } else if(single_use) {
            if(raw_base_f16) {
                mutable_base_f16=&cache.sdr_base;
                q.release_sdr_base = [&cache] { std::vector<uint16_t>().swap(cache.sdr_base); };
            } else if(use_mapped_base) {
                q.release_sdr_base = [&cache] { std::vector<float>().swap(cache.mapped_sdr); };
            }
        }
        const int cg=gamut==UHDR_CG_BT_2100?2:gamut==UHDR_CG_DISPLAY_P3?1:0;
        if (single_use) q.release_input = [&cache] { cache.discard_render(); };
        int rc;
        if(cache.scrgb) {
            StillSourceColor color;color.bits=cache.half_jxr?16:32;color.exponent_bits=cache.half_jxr?5:8;
            color.transfer=8;color.primaries=1;color.intensity_target=80.f;
            if(cache.half_jxr) {
                const size_t n=size_t(out_w)*out_h*4;
                std::vector<uint16_t> half(n);
                std::transform(linear_ptr,linear_ptr+n,half.begin(),float_to_half);
                rc=encode_jxl_source(out_w,out_h,half.data(),true,color,path.c_str(),q);
            } else rc=encode_jxl_source(out_w,out_h,linear_ptr,true,color,path.c_str(),q);
        } else if(scrgb_output(o)) {
            // Working pixels use 203 nits per unit. scRGB uses 80 nits and
            // BT.709 primaries; retain signed/extended samples and straight alpha.
            // Only reusable sessions need a copy of the unmodified render.
            std::vector<float> scrgb;
            if(post_resized) {
                scrgb=std::move(post_linear);
            } else if(single_use) {
                scrgb=std::move(linear);
                cache.discard_render();
            } else {
                scrgb=linear;
            }
            q.release_input = [&scrgb] { std::vector<float>().swap(scrgb); };
            for(size_t i=0;i<scrgb.size();i+=4) {
                float& r=scrgb[i];float& g=scrgb[i+1];float& b=scrgb[i+2];
                if(gamut==UHDR_CG_BT_2100)linear_bt2020_to_bt709(r,g,b);
                else if(gamut==UHDR_CG_DISPLAY_P3)linear_p3_to_bt709(r,g,b);
                r*=kSdrWhiteNits/80.f;g*=kSdrWhiteNits/80.f;b*=kSdrWhiteNits/80.f;
            }
            StillSourceColor color;color.bits=32;color.exponent_bits=8;
            color.transfer=8;color.primaries=1;color.intensity_target=80.f;
            rc=encode_jxl_source(out_w,out_h,scrgb.data(),true,color,path.c_str(),q);
        } else if(o.target==Target::png||o.target==Target::png_hdr||o.target==Target::png_hlg) {
            const int transfer=o.target==Target::png_hlg?18:o.target==Target::png_hdr?16:13;
            rc=encode_png_f32(out_w,out_h,o.target==Target::png?export_pixels:linear_ptr,gamut,transfer,q.png_depth(q.source_bits),path.c_str(),q);
        } else if(o.target==Target::webp) {
            rc=encode_webp_f32(out_w,out_h,export_pixels,gamut,path.c_str(),q);
        } else if(o.target==Target::jxl_gainmap) {
            rc=encode_jxl_gain_map(out_w,out_h,linear_ptr,gamut,path.c_str(),q,export_base,export_base_f16,mutable_base_f16);
        } else if(o.target==Target::jxl_hlg) {
            rc=encode_jxl_f32(out_w,out_h,linear_ptr,gamut,true,path.c_str(),q,false,true);
        } else if(o.target==Target::avif_hlg) {
            rc=encode_avif_f32(out_w,out_h,linear_ptr,gamut,3,path.c_str(),q);
        } else rc=encode_still_export_f32(sdr_target?export_pixels:linear_ptr,out_w,out_h,cg,static_cast<int>(o.target),path.c_str(),q,export_base,export_base_f16,mutable_base_f16);
        require(rc==0,"Image encode failed (codec "+std::to_string(rc)+")");
        result.width=out_w;result.height=out_h;result.gainmap=gain_output;
        result.transfer=hlg_target(o.target)?18:o.target==Target::avif_pq||o.target==Target::jxl_pq||o.target==Target::png_hdr?16:0;
        result.encoding=result.gainmap?"gainmap":result.transfer==18?"hlg":result.transfer==16?"pq":(linear_jxl(o.target)||cache.scrgb)?"linear":"sdr";
        }
    }
    if(memory_output) {
        require(!memory_output->empty(),"Encoder produced no output");
        return result;
    }
    require(std::filesystem::file_size(stage->file)>0,"Encoder produced no output");stage->publish(output,o.overwrite);return result;
}
Preview preview(const std::filesystem::path& input,unsigned edge) {
    return preview(input,edge,{});
}
Preview preview(const std::filesystem::path& input,unsigned edge,const std::function<bool()>& cancelled) {
    require(edge>0&&edge<=1024,"Preview edge must be 1..1024");
    return preview_bytes(read(input,cancelled),edge,nullptr,cancelled);
}
Preview preview_bytes(const std::vector<uint8_t>& bytes,unsigned edge,ImageInfo* source_info,const std::function<bool()>& cancelled) {
    require(edge>0&&edge<=1024,"Preview edge must be 1..1024");
    require(!bytes.empty()&&bytes.size()<=512u*1024*1024,"Input must be 1 byte to 512 MiB");
    if(cancelled&&cancelled())throw std::runtime_error("Preview cancelled");
    edge=std::min(edge,768u);
    JxrcThreadBudget budget(1);
    const int format=kind(bytes);
    if(source_info) {
        *source_info={};
        // Regular rasters supply this from the actual decode below. Other
        // codecs have header inspectors that reuse the same in-memory bytes.
        if(format!=6&&format!=7)try{*source_info=inspect_bytes(bytes);}catch(const std::exception&){/* Metadata failure must not suppress a usable preview. */}
    }
    if(cancelled&&cancelled())throw std::runtime_error("Preview cancelled");
    std::vector<uint16_t> linear;std::vector<uint8_t> raw_pixels;
    unsigned w=0,h=0,raster_orientation=1;uhdr_color_gamut_t gamut=UHDR_CG_BT_709;bool hdr=false;int gain=0,transfer=0,rc=0;
    DecodedAnimationFrame heif_frame;
    const bool heif_sequence=format==7&&decode_heif_animation(bytes.data(),bytes.size(),
        [&](DecodedAnimationFrame&& frame){heif_frame=std::move(frame);},true,cancelled);
    if(format==0)jpeg_linear(bytes,linear,w,h,gamut,hdr,edge);
    else if(format==7&&!heif_sequence) {
        if(source_info)try{*source_info=inspect_bytes(bytes);}catch(const std::exception&){}
        rc=decode_heif_to_linear_f16(bytes.data(),bytes.size(),linear,w,h,&gamut,edge);
    }
    else if(format==1)rc=decode_avif_to_linear_f16(bytes.data(),bytes.size(),linear,w,h,&gain,&transfer,&gamut,edge,nullptr);
    else if(format==3)rc=decode_jxl_to_linear_f16(bytes.data(),bytes.size(),linear,w,h,&gamut,&hdr,&transfer,false,edge,false,nullptr,nullptr);
    else if(format==4)rc=decode_jxr_memory(bytes.data(),bytes.size(),linear,w,h,&gamut,std::min(edge,768u));
    else if(format==6||heif_sequence) {
        auto first=std::move(heif_frame);
        const bool animated=heif_sequence||decode_raster_animation(bytes.data(),bytes.size(),
            [&](DecodedAnimationFrame&& frame){first=std::move(frame);},true,cancelled);
        auto raster=animated?std::move(first.image):decode_regular(bytes.data(),bytes.size());
        if(source_info) {
            *source_info=inspect_regular(raster);
            if(animated) {
                if(raster.format=="GIF") {
                    try {source_info->animated=inspect_gif(bytes.data(),bytes.size()).animated;}
                    catch(const std::exception&) {/* Keep a usable first frame. */}
                } else source_info->animated=true;
            }
        }
        w=raster.width;h=raster.height;raster_orientation=raster.orientation;
        if(!raster.floating_pixels.empty()) {
            auto reduced=reduce_preview(raster.floating_pixels.data(),w,h,size_t(w)*4,4,edge);
            if(!reduced.empty())raster.floating_pixels=std::move(reduced);
        } else if(raster.bits>8) {
            const auto preview_pixels=reduce_preview(reinterpret_cast<const uint16_t*>(raster.pixels.data()),w,h,size_t(w)*4,4,edge);
            if(!preview_pixels.empty()){std::vector<uint8_t> reduced(preview_pixels.size()*2);std::memcpy(reduced.data(),preview_pixels.data(),reduced.size());raster.pixels=std::move(reduced);}
        } else {
            auto preview_pixels=reduce_preview(raster.pixels.data(),w,h,size_t(w)*4,4,edge);
            if(!preview_pixels.empty())raster.pixels=std::move(preview_pixels);
        }
        raster.width=w;raster.height=h;regular_to_linear(raster,linear,gamut);
    }
    else {
        std::vector<uint8_t> jpeg;bool embedded=false;
        if(raw_jpeg_thumbnail(bytes.data(),bytes.size(),jpeg)) {
            try {
                jpeg_linear(jpeg,linear,w,h,gamut,hdr,edge);
                const int orient=source_orientation(jpeg.data(),jpeg.size(),0,nullptr);
                require(orient>=1 && orient<=8,"Invalid RAW thumbnail orientation");
                raster_orientation=unsigned(orient);embedded=true;
            } catch(const std::exception&) {linear.clear();w=h=0;}
        }
        if(!embedded) {
            int cg=0;rc=decode_raw(bytes.data(),bytes.size(),RawControls{},false,edge,raw_pixels,w,h,cg);
            gamut=cg==2?UHDR_CG_BT_2100:cg==1?UHDR_CG_DISPLAY_P3:UHDR_CG_BT_709;
            if(rc==0){linear.resize(size_t(w)*h*4);std::memcpy(linear.data(),raw_pixels.data(),linear.size()*2);}
        }
    }
    require(rc==0&&w&&h&&linear.size()==size_t(w)*h*4,"Thumbnail decode failed");
    if(cancelled&&cancelled())throw std::runtime_error("Preview cancelled");
    scale_rgba_f16_max_edge(linear,w,h,edge);
    const int orient=format==7?1:(format==6||format==5)?int(raster_orientation):source_orientation(bytes.data(),bytes.size(),format,nullptr);
    require(orient>=1&&orient<=8,"Unsupported thumbnail orientation/crop");
    Preview output;output.width=orient>=5?h:w;output.height=orient>=5?w:h;output.rgba.resize(size_t(w)*h*4);
    for(unsigned y=0;y<h;++y)for(unsigned x=0;x<w;++x) {
        unsigned dx=x,dy=y;
        switch(orient){case 2:dx=w-1-x;break;case 3:dx=w-1-x;dy=h-1-y;break;case 4:dy=h-1-y;break;
            case 5:dx=y;dy=x;break;case 6:dx=h-1-y;dy=x;break;case 7:dx=h-1-y;dy=w-1-x;break;case 8:dx=y;dy=w-1-x;break;}
        const size_t i=(size_t(y)*w+x)*4,o=(size_t(dy)*output.width+dx)*4;
        float r=half_to_float(linear[i]),g=half_to_float(linear[i+1]),b=half_to_float(linear[i+2]);
        if(gamut==UHDR_CG_DISPLAY_P3)linear_p3_to_bt709(r,g,b);
        if(gamut==UHDR_CG_BT_2100)linear_bt2020_to_bt709(r,g,b);
        // A simple display-only shoulder keeps bright thumbnails readable.
        const float peak=std::max({r,g,b,1.f});
        const float scale=peak>1.f?1.f/peak:1.f;
        output.rgba[o]=linear_to_srgb_u8(r*scale);output.rgba[o+1]=linear_to_srgb_u8(g*scale);output.rgba[o+2]=linear_to_srgb_u8(b*scale);
        output.rgba[o+3]=uint8_t(std::clamp(half_to_float(linear[i+3]),0.f,1.f)*255.f+0.5f);
    }
    return output;
}
std::string version() {return JXRC_VERSION;}
} // namespace jxrc
