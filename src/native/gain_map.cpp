#include "image_size.h"
#include "gain_map.h"
#include "hdr_parallel.h"
#include "linear_color_profile.h"
#include <avif/internal.h>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>

namespace {
using Image=std::unique_ptr<avifImage,decltype(&avifImageDestroy)>;
struct Rgb {
    avifRGBImage value{};
    explicit Rgb(const avifImage* image) {
        avifRGBImageSetDefaults(&value,image);value.format=AVIF_RGB_FORMAT_RGBA;
        value.alphaPremultiplied=AVIF_FALSE;value.maxThreads=int(hdr_pixel_jobs(size_t(image->width)*image->height));
    }
    ~Rgb(){avifRGBImageFreePixels(&value);}
    bool decode(const avifImage* image){return avifRGBImageAllocatePixels(&value)==AVIF_RESULT_OK&&avifImageYUVToRGB(image,&value)==AVIF_RESULT_OK;}
    unsigned code(unsigned x,unsigned y,unsigned c) const {
        const auto* row=value.pixels+size_t(y)*value.rowBytes;
        if(value.depth==8)return row[size_t(x)*4+c];
        uint16_t result;std::memcpy(&result,row+(size_t(x)*4+c)*2,2);return result;
    }
};
bool dimensions(const avifImage* image){return image&&image->width&&image->height&&fits_working_image(image->width,image->height)&&image->depth>=8&&image->depth<=16;}
double fraction(avifUnsignedFraction f){return f.d?double(f.n)/f.d:NAN;}
double fraction(avifSignedFraction f){return f.d?double(f.n)/f.d:NAN;}
bool profile(avifColorPrimaries cp,const avifRWData& icc,skcms_ICCProfile& linear) {
    skcms_Matrix3x3 matrix{};
    if(icc.size) {
        skcms_ICCProfile source{};
        if(icc.size>16u*1024*1024||!skcms_Parse(icc.data,icc.size,&source)||!source.has_toXYZD50)return false;
        matrix=source.toXYZD50;
    } else {
        if(cp==0||cp==2||cp==3||cp>22)return false;
        double m[3][3];if(!avifColorPrimariesComputeRGBToXYZD50Matrix(cp,m))return false;
        for(int r=0;r<3;++r)for(int c=0;c<3;++c)matrix.vals[r][c]=float(m[r][c]);
    }
    skcms_Init(&linear);skcms_SetTransferFunction(&linear,skcms_Identity_TransferFunction());skcms_SetXYZD50(&linear,&matrix);
    return skcms_MakeUsableAsDestination(&linear);
}
bool conversion(const skcms_ICCProfile& source,const skcms_ICCProfile& dest,skcms_Matrix3x3& matrix) {
    skcms_Matrix3x3 inverse{};if(!skcms_Matrix3x3_invert(&dest.toXYZD50,&inverse))return false;
    matrix=skcms_Matrix3x3_concat(&inverse,&source.toXYZD50);return true;
}
void convert(const skcms_Matrix3x3& matrix,float* rgb) {
    float result[3]{};for(int r=0;r<3;++r)for(int c=0;c<3;++c)result[r]+=matrix.vals[r][c]*rgb[c];std::copy_n(result,3,rgb);
}
bool known(avifColorPrimaries cp){return cp==1||cp==9||cp==12;}
float weight(float headroom,float base,float alternate) {
    if(base==alternate)return 0;
    const float w=std::clamp((headroom-base)/(alternate-base),0.f,1.f);
    return alternate<base?-w:w;
}
struct CompactGainCodes {
    unsigned width=0, height=0, depth=8, channels=3;
    float maximum=255.f;
    std::vector<uint8_t> u8;
    std::vector<uint16_t> u16;
    const std::vector<float>* external=nullptr;

    bool empty() const {
        return external ? external->empty() : (u8.empty() && u16.empty());
    }
    unsigned raw(size_t pixel, unsigned c) const {
        const size_t idx = pixel * channels + (channels == 1 ? 0 : c);
        return depth == 8 ? unsigned(u8[idx]) : unsigned(u16[idx]);
    }
    float at(size_t pixel, unsigned c) const {
        if (external) return (*external)[pixel * channels + (channels == 1 ? 0 : c)];
        return raw(pixel, c) / maximum;
    }
};
bool decode_gain_map_compact(const avifGainMap* gain, CompactGainCodes& out) {
    out = {};
    if (!gain || !dimensions(gain->image)) return false;
    const unsigned w = gain->image->width, h = gain->image->height;
    const bool mono = gain->image->yuvFormat == AVIF_PIXEL_FORMAT_YUV400;
    const unsigned channels = mono ? 1u : 3u;
    const unsigned depth = gain->image->depth;
    out.width = w; out.height = h; out.depth = depth; out.channels = channels;
    out.maximum = float((1u << depth) - 1);
    const size_t count = size_t(w) * h * channels;
    if (depth == 8) out.u8.resize(count);
    else out.u16.resize(count);
    const unsigned strip_rows = 64u;
    const bool use_strips = h > strip_rows;
    auto copy_rows = [&](const Rgb& rgb, unsigned skip_top, unsigned dst_y, unsigned row_count) {
        for (unsigned y = 0; y < row_count; ++y) {
            const size_t dst_row = size_t(dst_y + y) * w * channels;
            for (unsigned x = 0; x < w; ++x) {
                for (unsigned c = 0; c < channels; ++c) {
                    const unsigned code = rgb.code(x, skip_top + y, c);
                    if (depth == 8) out.u8[dst_row + size_t(x) * channels + c] = uint8_t(code);
                    else out.u16[dst_row + size_t(x) * channels + c] = uint16_t(code);
                }
            }
        }
    };
    if (use_strips) {
        for (unsigned y = 0; y < h;) {
            const unsigned rows = std::min(strip_rows, h - y);
            const unsigned top = y ? 2u : 0u;
            const unsigned bottom = std::min(2u, h - y - rows);
            avifCropRect rect{0, y - top, w, top + rows + bottom};
            avifImage view{};
            if (avifImageSetViewRect(&view, gain->image, &rect) != AVIF_RESULT_OK) return false;
            view.icc = gain->image->icc;
            Rgb rgb(&view);
            if (!rgb.decode(&view)) return false;
            copy_rows(rgb, top, y, rows);
            y += rows;
        }
    } else {
        Rgb rgb(gain->image);
        if (!rgb.decode(gain->image)) return false;
        copy_rows(rgb, 0, 0, h);
    }
    return true;
}
struct GainCoordinate {size_t first,second;float fraction;};
GainCoordinate gain_coordinate(unsigned at,unsigned size,unsigned destination) {
    const double position=std::clamp((double(at)+.5)*size/destination-.5,0.,double(size-1));
    const unsigned first=unsigned(position);
    return {first,std::min(first+1,size-1),float(position-first)};
}
// Interpolate encoded gain codes before undoing the gain gamma.
void sample(const CompactGainCodes& codes,size_t row0,size_t row1,const GainCoordinate& x,float dy,float* out) {
    for(unsigned c=0;c<3;++c) {
        const float a=codes.at(row0+x.first,c),b=codes.at(row0+x.second,c),d=codes.at(row1+x.first,c),e=codes.at(row1+x.second,c);
        out[c]=(a+(b-a)*x.fraction)*(1-dy)+(d+(e-d)*x.fraction)*dy;
    }
}
bool valid_gain_map_metadata(const avifGainMap* gain) {
    if(!gain)return false;
    if(!std::isfinite(fraction(gain->baseHdrHeadroom))||!std::isfinite(fraction(gain->alternateHdrHeadroom)))return false;
    for(unsigned c=0;c<3;++c) {
        if(!std::isfinite(fraction(gain->gainMapMin[c]))||!std::isfinite(fraction(gain->gainMapMax[c]))||
           !std::isfinite(fraction(gain->gainMapGamma[c]))||fraction(gain->gainMapGamma[c])<=0.||
           !std::isfinite(fraction(gain->baseOffset[c]))||!std::isfinite(fraction(gain->alternateOffset[c])))
            return false;
    }
    return true;
}
avifColorPrimaries gamut_to_cp(uhdr_color_gamut_t g) {
    return g==UHDR_CG_BT_2100?AVIF_COLOR_PRIMARIES_BT2020:
        g==UHDR_CG_DISPLAY_P3?AVIF_COLOR_PRIMARIES_SMPTE432:AVIF_COLOR_PRIMARIES_BT709;
}
template<class SdrSample>
bool apply_gain_map_f32(std::vector<float>& linear,unsigned w,unsigned h,const avifGainMap* gain,
                        const CompactGainCodes& codes,unsigned gw,unsigned gh,bool native,unsigned gainMax,
                        float hdrWeight,float sdrWeight,const skcms_Matrix3x3& outputMatrix,
                        avifColorPrimaries outputCp,std::vector<float>& rgba,uhdr_color_gamut_t& gamut,
                        std::vector<SdrSample>* sdr) {
    const size_t count=size_t(w)*h;
    float lo[3],hi[3],gamma[3],baseOffset[3],altOffset[3];
    for(unsigned c=0;c<3;++c) {
        lo[c]=float(fraction(gain->gainMapMin[c]));hi[c]=float(fraction(gain->gainMapMax[c]));gamma[c]=1.f/float(fraction(gain->gainMapGamma[c]));
        baseOffset[c]=float(fraction(gain->baseOffset[c]));altOffset[c]=float(fraction(gain->alternateOffset[c]));
        if(!std::isfinite(lo[c])||!std::isfinite(hi[c])||!std::isfinite(gamma[c])||!std::isfinite(baseOffset[c])||!std::isfinite(altOffset[c]))return false;
    }
    std::vector<float> hdrBoost[3],sdrBoost[3];
    auto build_boost=[&](unsigned c,float weight,std::vector<float>& table) {
        if(!native||weight==0)return;
        table.resize(gainMax+1);
        for(unsigned i=0;i<=gainMax;++i) {
            const float value=i/float(gainMax);
            const float logGain=lo[c]+(hi[c]-lo[c])*std::pow(value,gamma[c]);
            table[i]=std::exp2(logGain*weight);
        }
    };
    for(unsigned c=0;c<3;++c) {
        build_boost(c,hdrWeight,hdrBoost[c]);
        if(sdr)build_boost(c,sdrWeight,sdrBoost[c]);
    }
    const bool resample=!native&&!codes.empty();
    std::vector<GainCoordinate> columns(resample?w:0);
    if(resample)for(unsigned x=0;x<w;++x)columns[x]=gain_coordinate(x,gw,w);
    std::vector<SdrSample> paired(sdr?count*4:0);std::atomic_bool valid{true};
    hdr_parallel_pixels(h,hdr_pixel_jobs(count),[&](size_t begin,size_t end,unsigned){
        for(unsigned y=unsigned(begin);y<end;++y) {
            const auto row=resample?gain_coordinate(y,gh,h):GainCoordinate{};
            for(unsigned x=0;x<w;++x) {
                const size_t pixelIndex=size_t(y)*w+x;
                const size_t at=pixelIndex*4;auto* p=linear.data()+at;
                float encoded[3]{};
                unsigned codeIndex[3]{};
                if(native)for(unsigned c=0;c<3;++c)codeIndex[c]=codes.external?unsigned(std::lround(codes.at(pixelIndex,c)*gainMax)):codes.raw(pixelIndex,c);
                else if(resample)sample(codes,row.first*size_t(gw),row.second*size_t(gw),columns[x],row.fraction,encoded);
                auto multiplier=[&](float value,unsigned c,const std::vector<float>& boost) {
                    if(native)return boost[codeIndex[c]];
                    const float curved=gamma[c]==1.f?encoded[c]:std::pow(encoded[c],gamma[c]);
                    return std::exp2((lo[c]+(hi[c]-lo[c])*curved)*value);
                };
                auto apply=[&](float value,float* out,const std::vector<float>* boost) {
                    for(unsigned c=0;c<3;++c)out[c]=value==0?p[c]:(p[c]+baseOffset[c])*multiplier(value,c,boost[c])-altOffset[c];
                    convert(outputMatrix,out);out[3]=p[3];
                    for(unsigned c=0;c<4;++c)if(!std::isfinite(out[c]))valid=false;
                };
                if(sdr) {
                    float sdr_px[4];
                    apply(sdrWeight,sdr_px,sdrBoost);
                    for(unsigned c=0;c<4;++c) {
                        if constexpr(std::is_same_v<SdrSample,float>)paired[at+c]=sdr_px[c];
                        else paired[at+c]=float_to_half(sdr_px[c]);
                    }
                }
                float hdr[4];apply(hdrWeight,hdr,hdrBoost);std::copy_n(hdr,4,p);
            }
        }
    });
    if(!valid)return false;
    rgba.swap(linear);if(sdr)sdr->swap(paired);
    gamut=outputCp==9?UHDR_CG_BT_2100:outputCp==12?UHDR_CG_DISPLAY_P3:UHDR_CG_BT_709;return true;
}

template<class SdrSample>
bool reconstruct_gain_map_impl(avifImage* image,std::vector<float>& rgba,uhdr_color_gamut_t& gamut,
                               std::vector<SdrSample>* sdr,const std::vector<float>* gainCodes,
                               bool release_source_planes) {
    if(!dimensions(image)||!image->gainMap||!dimensions(image->gainMap->image))return false;
    auto* gain=image->gainMap;avifDiagnostics diag{};
    if(avifGainMapValidateMetadata(gain,&diag)!=AVIF_RESULT_OK)return false;
    const float baseHead=float(fraction(gain->baseHdrHeadroom)),altHead=float(fraction(gain->alternateHdrHeadroom));
    if(!std::isfinite(baseHead)||!std::isfinite(altHead))return false;
    const float hdrWeight=weight(std::max(baseHead,altHead),baseHead,altHead);
    const float sdrWeight=weight(std::min(baseHead,altHead),baseHead,altHead);
    const bool mathBase=gain->useBaseColorSpace||(gain->altColorPrimaries==2&&!gain->altICC.size);
    const auto mathCp=mathBase?image->colorPrimaries:gain->altColorPrimaries;
    const auto& mathIcc=mathBase?image->icc:gain->altICC;
    const auto renditionCp=baseHead>=altHead?image->colorPrimaries:gain->altColorPrimaries;
    const auto& renditionIcc=baseHead>=altHead?image->icc:gain->altICC;
    const auto outputCp=!renditionIcc.size&&known(renditionCp)?renditionCp:avifColorPrimaries(AVIF_COLOR_PRIMARIES_BT2020);
    skcms_ICCProfile mathProfile{},outputProfile{},sourceProfile{};const avifRWData empty=AVIF_DATA_EMPTY;
    if(!profile(mathCp,mathIcc,mathProfile)||!profile(outputCp,empty,outputProfile))return false;
    skcms_Matrix3x3 outputMatrix{},inputMatrix{};
    if(!conversion(mathProfile,outputProfile,outputMatrix))return false;
    bool iccSource=image->icc.size!=0;
    if(iccSource) {
        if(image->icc.size>16u*1024*1024||!skcms_Parse(image->icc.data,image->icc.size,&sourceProfile))return false;
    } else if(!profile(image->colorPrimaries,empty,sourceProfile)||!conversion(sourceProfile,mathProfile,inputMatrix))return false;
    const unsigned w=image->width,h=image->height;const size_t count=size_t(w)*h;
    const unsigned maximum=(1u<<image->depth)-1;std::vector<float> linear(count*4);
    std::vector<float> transfer(maximum+1);
    if(!iccSource) {
        // Reject unspecified transfer functions rather than guessing an EOTF.
        if(image->transferCharacteristics==0||image->transferCharacteristics==2||image->transferCharacteristics==3||image->transferCharacteristics>18)return false;
        const auto eotf=avifTransferCharacteristicsGetGammaToLinearFunction(image->transferCharacteristics);
        if(!eotf)return false;
        for(unsigned i=0;i<=maximum;++i)transfer[i]=eotf(i/float(maximum));
        if(image->transferCharacteristics==AVIF_TRANSFER_CHARACTERISTICS_HLG)for(unsigned i=0;i<=maximum;++i) {
            const float v=i/float(maximum);
            transfer[i]=v<=.5f?4*v*v:(std::exp((v-.55991073f)/.17883277f)+.28466892f);
        }
    }
    float hlgCoefficients[3]{};
    const bool hlg=!iccSource&&image->transferCharacteristics==AVIF_TRANSFER_CHARACTERISTICS_HLG;
    if(hlg)avifColorPrimariesComputeYCoeffs(image->colorPrimaries,hlgCoefficients);
    auto convert_base_rows=[&](const Rgb& base,unsigned skip_top,unsigned dst_y,unsigned row_count) {
        hdr_parallel_pixels(row_count,hdr_pixel_jobs(size_t(w)*row_count),[&](size_t begin,size_t end,unsigned){
            for(unsigned y=unsigned(begin);y<end;++y)for(unsigned x=0;x<w;++x) {
                auto* p=linear.data()+(size_t(dst_y+y)*w+x)*4;
                for(unsigned c=0;c<3;++c)p[c]=iccSource?base.code(x,skip_top+y,c)/float(maximum):transfer[base.code(x,skip_top+y,c)];
                p[3]=base.code(x,skip_top+y,3)/float(maximum);
                if(!iccSource) {
                    if(hlg) {
                        const float sceneY=(hlgCoefficients[0]*p[0]+hlgCoefficients[1]*p[1]+hlgCoefficients[2]*p[2])/12.f;
                        const float scale=std::pow(std::max(sceneY,0.f),.2f)*1000.f/(12.f*203.f);
                        for(unsigned c=0;c<3;++c)p[c]*=scale;
                    }
                    convert(inputMatrix,p);
                }
            }
        });
    };
    const unsigned strip_rows=64u;
    if(h>strip_rows) {
        for(unsigned y=0;y<h;) {
            const unsigned rows=std::min(strip_rows,h-y);
            const unsigned top=y?2u:0u;
            const unsigned bottom=std::min(2u,h-y-rows);
            avifCropRect rect{0,y-top,w,top+rows+bottom};
            avifImage view{};
            if(avifImageSetViewRect(&view,image,&rect)!=AVIF_RESULT_OK)return false;
            view.icc=image->icc;
            Rgb base(&view);
            if(!base.decode(&view))return false;
            convert_base_rows(base,top,y,rows);
            y+=rows;
        }
    } else {
        Rgb base(image);
        if(!base.decode(image))return false;
        convert_base_rows(base,0,0,h);
    }
    if(iccSource&&!transform_linear_rgba(linear.data(),count,sourceProfile,mathProfile))return false;
    if(release_source_planes)avifImageFreePlanes(image,AVIF_PLANES_ALL);
    CompactGainCodes codes;
    unsigned gw=gain->image->width,gh=gain->image->height;
    if(gainCodes) {
        const size_t map_pixels=size_t(gw)*gh;
        if(gainCodes->size()==map_pixels)codes.channels=1;
        else if(gainCodes->size()==map_pixels*3)codes.channels=3;
        else return false;
        for(float code:*gainCodes)if(!std::isfinite(code)||code<0||code>1)return false;
        codes.width=gw;codes.height=gh;codes.external=gainCodes;
    } else if((hdrWeight!=0||(sdr&&sdrWeight!=0))&&!decode_gain_map_compact(gain,codes))return false;
    if(release_source_planes&&gain->image)avifImageFreePlanes(gain->image,AVIF_PLANES_ALL);
    // Native-resolution integer maps have a finite set of exact code values.
    const bool native=!gainCodes&&!codes.empty()&&gw==w&&gh==h;const unsigned gainMax=(1u<<gain->image->depth)-1;
    return apply_gain_map_f32(linear,w,h,gain,codes,gw,gh,native,gainMax,hdrWeight,sdrWeight,outputMatrix,outputCp,rgba,gamut,sdr);
}

template<class SdrSample>
bool reconstruct_gain_map_linear_impl(std::vector<float>& base_linear,unsigned w,unsigned h,
                                      uhdr_color_gamut_t base_gamut,const avifGainMap* gain,
                                      const std::vector<float>& gain_codes,unsigned gw,unsigned gh,
                                      std::vector<float>& rgba,uhdr_color_gamut_t& gamut,
                                      std::vector<SdrSample>* sdr) {
    if(!w||!h||!fits_working_image(w,h)||!gw||!gh||!fits_working_image(gw,gh))return false;
    const size_t map_pixels=size_t(gw)*gh;
    unsigned code_channels=0;
    if(gain_codes.size()==map_pixels)code_channels=1;
    else if(gain_codes.size()==map_pixels*3)code_channels=3;
    else return false;
    if(base_linear.size()!=size_t(w)*h*4)return false;
    if(!valid_gain_map_metadata(gain))return false;
    for(float code:gain_codes)if(!std::isfinite(code)||code<0.f||code>1.f)return false;
    const float baseHead=float(fraction(gain->baseHdrHeadroom)),altHead=float(fraction(gain->alternateHdrHeadroom));
    const float hdrWeight=weight(std::max(baseHead,altHead),baseHead,altHead);
    const float sdrWeight=weight(std::min(baseHead,altHead),baseHead,altHead);
    const avifColorPrimaries baseCp=gamut_to_cp(base_gamut);
    const bool mathBase=gain->useBaseColorSpace||(gain->altColorPrimaries==2&&!gain->altICC.size);
    const auto mathCp=mathBase?baseCp:gain->altColorPrimaries;
    const auto& mathIcc=mathBase?avifRWData{}:gain->altICC;
    const auto renditionCp=baseHead>=altHead?baseCp:gain->altColorPrimaries;
    const auto& renditionIcc=baseHead>=altHead?avifRWData{}:gain->altICC;
    const auto outputCp=!renditionIcc.size&&known(renditionCp)?renditionCp:avifColorPrimaries(AVIF_COLOR_PRIMARIES_BT2020);
    skcms_ICCProfile baseProfile{},mathProfile{},outputProfile{};const avifRWData empty=AVIF_DATA_EMPTY;
    if(!profile(baseCp,empty,baseProfile)||!profile(mathCp,mathIcc,mathProfile)||!profile(outputCp,empty,outputProfile))return false;
    skcms_Matrix3x3 inputMatrix{},outputMatrix{};
    if(!conversion(baseProfile,mathProfile,inputMatrix)||!conversion(mathProfile,outputProfile,outputMatrix))return false;
    if(baseCp!=mathCp||mathIcc.size) {
        const size_t count=size_t(w)*h;
        hdr_parallel_pixels(h,hdr_pixel_jobs(count),[&](size_t begin,size_t end,unsigned){
            for(unsigned y=unsigned(begin);y<end;++y)for(unsigned x=0;x<w;++x)
                convert(inputMatrix,base_linear.data()+(size_t(y)*w+x)*4);
        });
    }
    CompactGainCodes codes;
    codes.width=gw;codes.height=gh;codes.channels=code_channels;codes.external=&gain_codes;
    return apply_gain_map_f32(base_linear,w,h,gain,codes,gw,gh,false,0,hdrWeight,sdrWeight,outputMatrix,outputCp,rgba,gamut,sdr);
}
}

bool decode_gain_map_f32(const avifGainMap* gain,std::vector<float>& codes,unsigned& width,unsigned& height) {
    codes.clear();width=height=0;if(!gain||!dimensions(gain->image))return false;
    Rgb rgb(gain->image);if(!rgb.decode(gain->image))return false;
    width=gain->image->width;height=gain->image->height;const float maximum=float((1u<<rgb.value.depth)-1);
    codes.resize(size_t(width)*height*3);
    hdr_parallel_pixels(height,hdr_pixel_jobs(size_t(width)*height),[&](size_t begin,size_t end,unsigned){
        for(unsigned y=unsigned(begin);y<end;++y)for(unsigned x=0;x<width;++x)for(unsigned c=0;c<3;++c)
            codes[(size_t(y)*width+x)*3+c]=rgb.code(x,y,c)/maximum;
    });return true;
}

bool reconstruct_gain_map_f32(const avifImage* image,std::vector<float>& rgba,uhdr_color_gamut_t& gamut,std::vector<float>* sdr,const std::vector<float>* gainCodes) {
    return reconstruct_gain_map_impl(const_cast<avifImage*>(image),rgba,gamut,sdr,gainCodes,false);
}

bool reconstruct_gain_map_f32(avifImage* image,std::vector<float>& rgba,uhdr_color_gamut_t& gamut,std::vector<float>* sdr,const std::vector<float>* gainCodes,bool release_source_planes) {
    return reconstruct_gain_map_impl(image,rgba,gamut,sdr,gainCodes,release_source_planes);
}

bool reconstruct_gain_map_f32(avifImage* image,std::vector<float>& rgba,uhdr_color_gamut_t& gamut,std::vector<uint16_t>* sdr_f16,const std::vector<float>* gainCodes,bool release_source_planes) {
    return reconstruct_gain_map_impl(image,rgba,gamut,sdr_f16,gainCodes,release_source_planes);
}

bool reconstruct_gain_map_linear_f32(std::vector<float>& base_linear,unsigned w,unsigned h,
                                     uhdr_color_gamut_t base_gamut,const avifGainMap* gain,
                                     const std::vector<float>& gain_codes,unsigned gw,unsigned gh,
                                     std::vector<float>& rgba,uhdr_color_gamut_t& gamut,
                                     std::vector<float>* sdr) {
    return reconstruct_gain_map_linear_impl(base_linear,w,h,base_gamut,gain,gain_codes,gw,gh,rgba,gamut,sdr);
}

bool reconstruct_gain_map_linear_f32(std::vector<float>& base_linear,unsigned w,unsigned h,
                                     uhdr_color_gamut_t base_gamut,const avifGainMap* gain,
                                     const std::vector<float>& gain_codes,unsigned gw,unsigned gh,
                                     std::vector<float>& rgba,uhdr_color_gamut_t& gamut,
                                     std::vector<uint16_t>* sdr_f16) {
    return reconstruct_gain_map_linear_impl(base_linear,w,h,base_gamut,gain,gain_codes,gw,gh,rgba,gamut,sdr_f16);
}

struct GainMapStripReconstructor::Impl {
    const avifImage* image = nullptr;
    unsigned w = 0, h = 0, gw = 0, gh = 0;
    unsigned maximum = 255, gain_max = 255;
    float hdr_weight = 0.f, sdr_weight = 0.f;
    bool icc_source = false, hlg = false, native = false, resample = false;
    skcms_ICCProfile math_profile{}, source_profile{};
    skcms_Matrix3x3 input_matrix{}, output_matrix{};
    std::vector<float> transfer;
    float hlg_coeffs[3]{};
    CompactGainCodes codes;
    float lo[3]{}, hi[3]{}, gamma[3]{}, base_offset[3]{}, alt_offset[3]{};
    std::vector<float> hdr_boost[3], sdr_boost[3];
    std::vector<GainCoordinate> columns;
    uhdr_color_gamut_t gamut = UHDR_CG_BT_709;
};

GainMapStripReconstructor::GainMapStripReconstructor() = default;
GainMapStripReconstructor::~GainMapStripReconstructor() = default;
GainMapStripReconstructor::GainMapStripReconstructor(GainMapStripReconstructor&&) noexcept = default;
GainMapStripReconstructor& GainMapStripReconstructor::operator=(GainMapStripReconstructor&&) noexcept = default;

bool GainMapStripReconstructor::init(avifImage* image, const std::vector<float>* gain_codes, bool release_gain_planes) {
    impl_.reset();
    if (!dimensions(image) || !image->gainMap || !dimensions(image->gainMap->image)) return false;
    auto* gain = image->gainMap;
    avifDiagnostics diag{};
    if (avifGainMapValidateMetadata(gain, &diag) != AVIF_RESULT_OK) return false;
    auto s = std::make_unique<Impl>();
    const float base_head = float(fraction(gain->baseHdrHeadroom));
    const float alt_head = float(fraction(gain->alternateHdrHeadroom));
    if (!std::isfinite(base_head) || !std::isfinite(alt_head)) return false;
    s->hdr_weight = weight(std::max(base_head, alt_head), base_head, alt_head);
    s->sdr_weight = weight(std::min(base_head, alt_head), base_head, alt_head);
    const bool math_base = gain->useBaseColorSpace || (gain->altColorPrimaries == 2 && !gain->altICC.size);
    const auto math_cp = math_base ? image->colorPrimaries : gain->altColorPrimaries;
    const auto& math_icc = math_base ? image->icc : gain->altICC;
    const auto rendition_cp = base_head >= alt_head ? image->colorPrimaries : gain->altColorPrimaries;
    const auto& rendition_icc = base_head >= alt_head ? image->icc : gain->altICC;
    const auto output_cp = !rendition_icc.size && known(rendition_cp) ? rendition_cp : avifColorPrimaries(AVIF_COLOR_PRIMARIES_BT2020);
    skcms_ICCProfile output_profile{};
    const avifRWData empty = AVIF_DATA_EMPTY;
    if (!profile(math_cp, math_icc, s->math_profile) || !profile(output_cp, empty, output_profile)) return false;
    if (!conversion(s->math_profile, output_profile, s->output_matrix)) return false;
    s->icc_source = image->icc.size != 0;
    if (s->icc_source) {
        if (image->icc.size > 16u * 1024 * 1024 || !skcms_Parse(image->icc.data, image->icc.size, &s->source_profile)) return false;
    } else if (!profile(image->colorPrimaries, empty, s->source_profile) || !conversion(s->source_profile, s->math_profile, s->input_matrix)) {
        return false;
    }
    s->w = image->width;
    s->h = image->height;
    s->maximum = (1u << image->depth) - 1;
    if (!s->icc_source) {
        if (image->transferCharacteristics == 0 || image->transferCharacteristics == 2 ||
            image->transferCharacteristics == 3 || image->transferCharacteristics > 18) return false;
        const auto eotf = avifTransferCharacteristicsGetGammaToLinearFunction(image->transferCharacteristics);
        if (!eotf) return false;
        s->transfer.resize(s->maximum + 1);
        for (unsigned i = 0; i <= s->maximum; ++i) s->transfer[i] = eotf(i / float(s->maximum));
        if (image->transferCharacteristics == AVIF_TRANSFER_CHARACTERISTICS_HLG) {
            s->hlg = true;
            for (unsigned i = 0; i <= s->maximum; ++i) {
                const float v = i / float(s->maximum);
                s->transfer[i] = v <= .5f ? 4 * v * v : (std::exp((v - .55991073f) / .17883277f) + .28466892f);
            }
            avifColorPrimariesComputeYCoeffs(image->colorPrimaries, s->hlg_coeffs);
        }
    }
    s->gw = gain->image->width;
    s->gh = gain->image->height;
    if (gain_codes) {
        const size_t map_pixels = size_t(s->gw) * s->gh;
        if (gain_codes->size() == map_pixels) s->codes.channels = 1;
        else if (gain_codes->size() == map_pixels * 3) s->codes.channels = 3;
        else return false;
        for (float code : *gain_codes) if (!std::isfinite(code) || code < 0 || code > 1) return false;
        s->codes.width = s->gw;
        s->codes.height = s->gh;
        s->codes.external = gain_codes;
    } else if ((s->hdr_weight != 0 || s->sdr_weight != 0) && !decode_gain_map_compact(gain, s->codes)) {
        return false;
    }
    if (release_gain_planes && gain->image) avifImageFreePlanes(gain->image, AVIF_PLANES_ALL);
    s->native = !gain_codes && !s->codes.empty() && s->gw == s->w && s->gh == s->h;
    s->resample = !s->native && !s->codes.empty();
    s->gain_max = (1u << gain->image->depth) - 1;
    for (unsigned c = 0; c < 3; ++c) {
        s->lo[c] = float(fraction(gain->gainMapMin[c]));
        s->hi[c] = float(fraction(gain->gainMapMax[c]));
        s->gamma[c] = 1.f / float(fraction(gain->gainMapGamma[c]));
        s->base_offset[c] = float(fraction(gain->baseOffset[c]));
        s->alt_offset[c] = float(fraction(gain->alternateOffset[c]));
        if (!std::isfinite(s->lo[c]) || !std::isfinite(s->hi[c]) || !std::isfinite(s->gamma[c]) ||
            !std::isfinite(s->base_offset[c]) || !std::isfinite(s->alt_offset[c])) return false;
    }
    auto build_boost = [&](unsigned c, float wgt, std::vector<float>& table) {
        if (!s->native || wgt == 0) return;
        table.resize(s->gain_max + 1);
        for (unsigned i = 0; i <= s->gain_max; ++i) {
            const float value = i / float(s->gain_max);
            const float log_gain = s->lo[c] + (s->hi[c] - s->lo[c]) * std::pow(value, s->gamma[c]);
            table[i] = std::exp2(log_gain * wgt);
        }
    };
    for (unsigned c = 0; c < 3; ++c) {
        build_boost(c, s->hdr_weight, s->hdr_boost[c]);
        build_boost(c, s->sdr_weight, s->sdr_boost[c]);
    }
    if (s->resample) {
        s->columns.resize(s->w);
        for (unsigned x = 0; x < s->w; ++x) s->columns[x] = gain_coordinate(x, s->gw, s->w);
    }
    s->gamut = output_cp == 9 ? UHDR_CG_BT_2100 : output_cp == 12 ? UHDR_CG_DISPLAY_P3 : UHDR_CG_BT_709;
    s->image = image;
    impl_ = std::move(s);
    return true;
}

unsigned GainMapStripReconstructor::width() const { return impl_ ? impl_->w : 0; }
unsigned GainMapStripReconstructor::height() const { return impl_ ? impl_->h : 0; }
uhdr_color_gamut_t GainMapStripReconstructor::gamut() const { return impl_ ? impl_->gamut : UHDR_CG_BT_709; }

bool GainMapStripReconstructor::reconstruct_strip(unsigned y0, unsigned rows,
                                                  std::vector<float>& hdr_strip,
                                                  std::vector<float>* sdr_strip) const {
    if (!impl_ || !impl_->image || !rows || y0 >= impl_->h || rows > impl_->h - y0) return false;
    const auto& s = *impl_;
    const size_t strip_pixels = size_t(s.w) * rows;
    hdr_strip.resize(strip_pixels * 4);
    if (sdr_strip) sdr_strip->resize(strip_pixels * 4);

    const unsigned top = y0 ? 2u : 0u;
    const unsigned bottom = std::min(2u, s.h - y0 - rows);
    avifImage view{};
    const avifImage* src = s.image;
    if (y0 != 0 || rows != s.h) {
        avifCropRect rect{0, y0 - top, s.w, top + rows + bottom};
        if (avifImageSetViewRect(&view, s.image, &rect) != AVIF_RESULT_OK) return false;
        view.icc = s.image->icc;
        src = &view;
    }
    Rgb base(src);
    if (!base.decode(src)) return false;

    const unsigned skip_top = (src == s.image) ? 0u : top;
    const unsigned jobs = hdr_pixel_jobs(strip_pixels);
    hdr_parallel_pixels(rows, jobs, [&](size_t begin, size_t end, unsigned) {
        for (unsigned dy = unsigned(begin); dy < end; ++dy) {
            for (unsigned x = 0; x < s.w; ++x) {
                auto* p = hdr_strip.data() + (size_t(dy) * s.w + x) * 4;
                for (unsigned c = 0; c < 3; ++c) {
                    p[c] = s.icc_source ? base.code(x, skip_top + dy, c) / float(s.maximum)
                                        : s.transfer[base.code(x, skip_top + dy, c)];
                }
                p[3] = base.code(x, skip_top + dy, 3) / float(s.maximum);
                if (!s.icc_source) {
                    if (s.hlg) {
                        const float scene_y = (s.hlg_coeffs[0] * p[0] + s.hlg_coeffs[1] * p[1] + s.hlg_coeffs[2] * p[2]) / 12.f;
                        const float scale = std::pow(std::max(scene_y, 0.f), .2f) * 1000.f / (12.f * 203.f);
                        for (unsigned c = 0; c < 3; ++c) p[c] *= scale;
                    }
                    convert(s.input_matrix, p);
                }
            }
        }
    });
    if (s.icc_source && !transform_linear_rgba(hdr_strip.data(), strip_pixels, s.source_profile, s.math_profile)) {
        return false;
    }

    std::atomic_bool valid{true};
    hdr_parallel_pixels(rows, jobs, [&](size_t begin, size_t end, unsigned) {
        for (unsigned dy = unsigned(begin); dy < end; ++dy) {
            const unsigned y = y0 + dy;
            const auto row = s.resample ? gain_coordinate(y, s.gh, s.h) : GainCoordinate{};
            for (unsigned x = 0; x < s.w; ++x) {
                const size_t strip_at = (size_t(dy) * s.w + x) * 4;
                const size_t pixel_index = size_t(y) * s.w + x;
                auto* p = hdr_strip.data() + strip_at;
                float encoded[3]{};
                unsigned code_index[3]{};
                if (s.native) {
                    for (unsigned c = 0; c < 3; ++c) {
                        code_index[c] = s.codes.external
                            ? unsigned(std::lround(s.codes.at(pixel_index, c) * s.gain_max))
                            : s.codes.raw(pixel_index, c);
                    }
                } else if (s.resample) {
                    sample(s.codes, row.first * size_t(s.gw), row.second * size_t(s.gw), s.columns[x], row.fraction, encoded);
                }
                auto multiplier = [&](float wgt, unsigned c, const std::vector<float>& boost) {
                    if (s.native) return boost[code_index[c]];
                    const float curved = s.gamma[c] == 1.f ? encoded[c] : std::pow(encoded[c], s.gamma[c]);
                    return std::exp2((s.lo[c] + (s.hi[c] - s.lo[c]) * curved) * wgt);
                };
                auto apply = [&](float wgt, float* out, const std::vector<float>* boost) {
                    for (unsigned c = 0; c < 3; ++c) {
                        out[c] = wgt == 0 ? p[c] : (p[c] + s.base_offset[c]) * multiplier(wgt, c, boost[c]) - s.alt_offset[c];
                    }
                    convert(s.output_matrix, out);
                    out[3] = p[3];
                    for (unsigned c = 0; c < 4; ++c) if (!std::isfinite(out[c])) valid = false;
                };
                if (sdr_strip) {
                    apply(s.sdr_weight, sdr_strip->data() + strip_at, s.sdr_boost);
                }
                float hdr[4];
                apply(s.hdr_weight, hdr, s.hdr_boost);
                std::copy_n(hdr, 4, p);
            }
        }
    });
    return valid;
}
