#include "image_size.h"
#include "gain_map.h"
#include "hdr_parallel.h"
#include "heif_decode.h"
#include "linear_color_profile.h"
#include <avif/internal.h>
#include <jpeglib.h>
#include <jxl/cms.h>
#include <jxl/decode_cxx.h>
#include <jxl/gain_map.h>
#include <jxl/resizable_parallel_runner_cxx.h>
#include <ultrahdr/gainmapmetadata.h>
#include <ultrahdr/icc.h>
#include <ultrahdr/jpegdecoderhelper.h>
#include <algorithm>
#include <atomic>
#include <csetjmp>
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
bool is_identity_matrix(const skcms_Matrix3x3& m) {
    for(int r=0;r<3;++r)for(int c=0;c<3;++c)
        if(std::abs(m.vals[r][c]-(r==c?1.f:0.f))>1e-6f)return false;
    return true;
}
bool build_icc_trc_lut(const skcms_ICCProfile& source,const skcms_ICCProfile& math_profile,
                       float lut[3][256],skcms_Matrix3x3& input_matrix) {
    if(source.has_A2B||!source.has_trc||!source.has_toXYZD50||source.data_color_space!=skcms_Signature_RGB)
        return false;
    skcms_ICCProfile linear_src{};
    skcms_Init(&linear_src);
    skcms_SetTransferFunction(&linear_src,skcms_Identity_TransferFunction());
    skcms_SetXYZD50(&linear_src,&source.toXYZD50);
    if(!skcms_MakeUsableAsDestination(&linear_src))return false;
    uint8_t ramp_u8[256*4];
    float ramp_f32[256*4];
    for(unsigned i=0;i<256;++i) {
        ramp_u8[i*4+0]=uint8_t(i);
        ramp_u8[i*4+1]=uint8_t(i);
        ramp_u8[i*4+2]=uint8_t(i);
        ramp_u8[i*4+3]=255;
    }
    if(!skcms_Transform(ramp_u8,skcms_PixelFormat_RGBA_8888,skcms_AlphaFormat_Unpremul,&source,
                        ramp_f32,skcms_PixelFormat_RGBA_ffff,skcms_AlphaFormat_Unpremul,&linear_src,256))
        return false;
    for(unsigned i=0;i<256;++i)for(unsigned c=0;c<3;++c)lut[c][i]=ramp_f32[i*4+c];
    return conversion(linear_src,math_profile,input_matrix);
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
float sample_mono(const CompactGainCodes& codes,size_t row0,size_t row1,const GainCoordinate& x,float dy) {
    const float a=codes.at(row0+x.first,0),b=codes.at(row0+x.second,0),d=codes.at(row1+x.first,0),e=codes.at(row1+x.second,0);
    return (a+(b-a)*x.fraction)*(1-dy)+(d+(e-d)*x.fraction)*dy;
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
    const bool output_identity=is_identity_matrix(outputMatrix);
    const bool mono_gain=codes.channels==1&&lo[0]==lo[1]&&lo[1]==lo[2]&&hi[0]==hi[1]&&hi[1]==hi[2]&&gamma[0]==gamma[1]&&gamma[1]==gamma[2];
    std::vector<GainCoordinate> columns(resample?w:0);
    if(resample)for(unsigned x=0;x<w;++x)columns[x]=gain_coordinate(x,gw,w);
    std::vector<SdrSample> paired(sdr?count*4:0);std::atomic_bool valid{true};
    hdr_parallel_pixels(h,hdr_pixel_jobs(count),[&](size_t begin,size_t end,unsigned){
        for(unsigned y=unsigned(begin);y<end;++y) {
            const auto row=resample?gain_coordinate(y,gh,h):GainCoordinate{};
            const size_t row0=row.first*size_t(gw),row1=row.second*size_t(gw);
            for(unsigned x=0;x<w;++x) {
                const size_t pixelIndex=size_t(y)*w+x;
                const size_t at=pixelIndex*4;auto* p=linear.data()+at;
                float encoded[3]{};
                float encoded_mono=0.f;
                unsigned codeIndex[3]{};
                if(native) {
                    if(mono_gain)codeIndex[0]=codeIndex[1]=codeIndex[2]=codes.external?unsigned(std::lround(codes.at(pixelIndex,0)*gainMax)):codes.raw(pixelIndex,0);
                    else for(unsigned c=0;c<3;++c)codeIndex[c]=codes.external?unsigned(std::lround(codes.at(pixelIndex,c)*gainMax)):codes.raw(pixelIndex,c);
                } else if(resample) {
                    if(mono_gain)encoded_mono=sample_mono(codes,row0,row1,columns[x],row.fraction);
                    else sample(codes,row0,row1,columns[x],row.fraction,encoded);
                }
                const float mono_curved=mono_gain&&resample?(gamma[0]==1.f?encoded_mono:std::pow(encoded_mono,gamma[0])):0.f;
                const float mono_log=mono_gain&&resample?(lo[0]+(hi[0]-lo[0])*mono_curved):0.f;
                auto apply=[&](float value,float* out,const std::vector<float>* boost) {
                    if(value==0.f) {
                        out[0]=p[0];out[1]=p[1];out[2]=p[2];
                    } else if(native) {
                        for(unsigned c=0;c<3;++c)out[c]=(p[c]+baseOffset[c])*boost[c][codeIndex[c]]-altOffset[c];
                    } else if(mono_gain) {
                        const float mult=std::exp2(mono_log*value);
                        for(unsigned c=0;c<3;++c)out[c]=(p[c]+baseOffset[c])*mult-altOffset[c];
                    } else {
                        for(unsigned c=0;c<3;++c) {
                            const float curved=gamma[c]==1.f?encoded[c]:std::pow(encoded[c],gamma[c]);
                            out[c]=(p[c]+baseOffset[c])*std::exp2((lo[c]+(hi[c]-lo[c])*curved)*value)-altOffset[c];
                        }
                    }
                    if(!output_identity)convert(outputMatrix,out);
                    out[3]=p[3];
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
    float icc_trc_lut[3][256]{};
    bool use_icc_lut=false;
    if(iccSource) {
        if(image->icc.size>16u*1024*1024||!skcms_Parse(image->icc.data,image->icc.size,&sourceProfile))return false;
        if(image->depth==8)use_icc_lut=build_icc_trc_lut(sourceProfile,mathProfile,icc_trc_lut,inputMatrix);
    } else if(!profile(image->colorPrimaries,empty,sourceProfile)||!conversion(sourceProfile,mathProfile,inputMatrix))return false;
    const bool input_identity=(!iccSource||use_icc_lut)&&is_identity_matrix(inputMatrix);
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
                if(use_icc_lut) {
                    for(unsigned c=0;c<3;++c)p[c]=icc_trc_lut[c][base.code(x,skip_top+y,c)];
                } else {
                    for(unsigned c=0;c<3;++c)p[c]=iccSource?base.code(x,skip_top+y,c)/float(maximum):transfer[base.code(x,skip_top+y,c)];
                }
                p[3]=base.code(x,skip_top+y,3)/float(maximum);
                if(!iccSource) {
                    if(hlg) {
                        const float sceneY=(hlgCoefficients[0]*p[0]+hlgCoefficients[1]*p[1]+hlgCoefficients[2]*p[2])/12.f;
                        const float scale=std::pow(std::max(sceneY,0.f),.2f)*1000.f/(12.f*203.f);
                        for(unsigned c=0;c<3;++c)p[c]*=scale;
                    }
                    if(!input_identity)convert(inputMatrix,p);
                } else if(use_icc_lut&&!input_identity) {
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
    if(iccSource&&!use_icc_lut&&!transform_linear_rgba(linear.data(),count,sourceProfile,mathProfile))return false;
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

namespace {
using UhdrOwner = std::unique_ptr<uhdr_codec_private_t, void (*)(uhdr_codec_private_t*)>;

bool is_apple_gainmap_jpeg_local(const void* map_data, size_t map_size) {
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

int primary_from_gamut(uhdr_color_gamut_t g) {
    return g == UHDR_CG_BT_2100 ? 9 : g == UHDR_CG_DISPLAY_P3 ? 12 : 1;
}

struct JpegStreamState {
    jpeg_decompress_struct decoder{};
    jpeg_error_mgr error{};
    std::jmp_buf jump;
    const uint8_t* data = nullptr;
    size_t size = 0;
    bool active = false;
    unsigned next_scanline = 0;
    ~JpegStreamState() {
        if (active) jpeg_destroy_decompress(&decoder);
    }
    static void on_error(j_common_ptr info) {
        auto* state = static_cast<JpegStreamState*>(info->client_data);
        std::longjmp(state->jump, 1);
    }
    void close() {
        if (active) {
            jpeg_destroy_decompress(&decoder);
            active = false;
        }
        next_scanline = 0;
    }
    bool start(const uint8_t* src, size_t len) {
        close();
        data = src;
        size = len;
        decoder = {};
        decoder.err = jpeg_std_error(&error);
        error.error_exit = on_error;
        decoder.client_data = this;
        if (setjmp(jump)) {
            close();
            return false;
        }
        jpeg_create_decompress(&decoder);
        active = true;
        jpeg_mem_src(&decoder, data, size);
        if (jpeg_read_header(&decoder, TRUE) != JPEG_HEADER_OK) {
            close();
            return false;
        }
        decoder.out_color_space = JCS_EXT_RGBA;
        if (!jpeg_start_decompress(&decoder)) {
            close();
            return false;
        }
        next_scanline = 0;
        return true;
    }
    bool read_rows(unsigned y0, unsigned rows, unsigned w, uint8_t* dst, uint8_t* scratch_row) {
        if (!active || y0 < next_scanline) {
            if (!start(data, size)) return false;
        }
        if (setjmp(jump)) {
            close();
            return false;
        }
        while (next_scanline < y0) {
            JSAMPROW row = scratch_row;
            if (jpeg_read_scanlines(&decoder, &row, 1) != 1) return false;
            ++next_scanline;
        }
        for (unsigned dy = 0; dy < rows; ++dy) {
            JSAMPROW row = dst + size_t(dy) * w * 4;
            if (jpeg_read_scanlines(&decoder, &row, 1) != 1) return false;
            ++next_scanline;
        }
        return true;
    }
};
} // namespace

struct GainMapStripReconstructor::Impl {
    const avifImage* image = nullptr;
    UhdrOwner uhdr{nullptr, uhdr_release_decoder};
    mutable std::unique_ptr<JpegStreamState> jpeg_stream;
    mutable std::vector<uint8_t> jpeg_strip;
    mutable std::vector<uint8_t> jpeg_skip_row;
    bool jpeg_mode = false;
    bool jxl_mode = false;
    std::vector<uint8_t> jxl_base_u8;
    std::vector<uint16_t> jxl_base_u16;
    unsigned jxl_base_channels = 3;
    bool opaque = false;
    unsigned w = 0, h = 0, gw = 0, gh = 0;
    unsigned maximum = 255, gain_max = 255;
    float hdr_weight = 0.f, sdr_weight = 0.f;
    bool icc_source = false, use_icc_lut = false, hlg = false;
    bool input_identity = false, output_identity = false;
    bool native = false, resample = false, mono_gain = false;
    skcms_ICCProfile math_profile{}, source_profile{};
    skcms_Matrix3x3 input_matrix{}, output_matrix{};
    float icc_trc_lut[3][256]{};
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
    s->output_identity = is_identity_matrix(s->output_matrix);
    s->icc_source = image->icc.size != 0;
    if (s->icc_source) {
        if (image->icc.size > 16u * 1024 * 1024 || !skcms_Parse(image->icc.data, image->icc.size, &s->source_profile)) return false;
        if (image->depth == 8) {
            s->use_icc_lut = build_icc_trc_lut(s->source_profile, s->math_profile, s->icc_trc_lut, s->input_matrix);
        }
    } else if (!profile(image->colorPrimaries, empty, s->source_profile) || !conversion(s->source_profile, s->math_profile, s->input_matrix)) {
        return false;
    }
    s->input_identity = (!s->icc_source || s->use_icc_lut) && is_identity_matrix(s->input_matrix);
    s->w = image->width;
    s->h = image->height;
    s->opaque = image->alphaPlane == nullptr;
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
    s->mono_gain = s->codes.channels == 1 &&
                   s->lo[0] == s->lo[1] && s->lo[1] == s->lo[2] &&
                   s->hi[0] == s->hi[1] && s->hi[1] == s->hi[2] &&
                   s->gamma[0] == s->gamma[1] && s->gamma[1] == s->gamma[2];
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

bool GainMapStripReconstructor::init_plain(const avifImage* image) {
    impl_.reset();
    if (!dimensions(image) || image->gainMap) return false;
    auto s = std::make_unique<Impl>();
    s->w = image->width;
    s->h = image->height;
    s->opaque = image->alphaPlane == nullptr;
    s->maximum = (1u << image->depth) - 1;
    s->hdr_weight = 0.f;
    s->sdr_weight = 0.f;
    s->output_identity = true;
    s->native = false;
    s->resample = false;
    const bool is_pq = image->transferCharacteristics == AVIF_TRANSFER_CHARACTERISTICS_SMPTE2084;
    const bool is_hlg = image->transferCharacteristics == AVIF_TRANSFER_CHARACTERISTICS_HLG;
    s->icc_source = image->icc.size != 0 && !is_pq && !is_hlg;
    const avifRWData empty = AVIF_DATA_EMPTY;
    if (s->icc_source) {
        if (image->icc.size > 16u * 1024 * 1024 || !skcms_Parse(image->icc.data, image->icc.size, &s->source_profile))
            return false;
        if (!make_linear_sdr_profile(s->source_profile, &s->math_profile, s->gamut))
            return false;
        if (image->depth == 8) {
            s->use_icc_lut = build_icc_trc_lut(s->source_profile, s->math_profile, s->icc_trc_lut, s->input_matrix);
        }
        s->input_identity = s->use_icc_lut && is_identity_matrix(s->input_matrix);
    } else {
        const auto cp = known(image->colorPrimaries)
            ? image->colorPrimaries
            : ((is_pq || is_hlg) ? avifColorPrimaries(AVIF_COLOR_PRIMARIES_BT2020) : avifColorPrimaries(AVIF_COLOR_PRIMARIES_BT709));
        if (image->transferCharacteristics == 0 || image->transferCharacteristics == 2 ||
            image->transferCharacteristics == 3 || image->transferCharacteristics > 18) return false;
        const auto eotf = avifTransferCharacteristicsGetGammaToLinearFunction(image->transferCharacteristics);
        if (!eotf) return false;
        s->transfer.resize(s->maximum + 1);
        for (unsigned i = 0; i <= s->maximum; ++i) s->transfer[i] = eotf(i / float(s->maximum));
        if (is_hlg) {
            s->hlg = true;
            for (unsigned i = 0; i <= s->maximum; ++i) {
                const float v = i / float(s->maximum);
                s->transfer[i] = v <= .5f ? 4 * v * v : (std::exp((v - .55991073f) / .17883277f) + .28466892f);
            }
            avifColorPrimariesComputeYCoeffs(cp, s->hlg_coeffs);
        }
        s->input_identity = true;
        s->gamut = cp == 9 ? UHDR_CG_BT_2100 : cp == 12 ? UHDR_CG_DISPLAY_P3 : UHDR_CG_BT_709;
    }
    s->image = image;
    impl_ = std::move(s);
    return true;
}

bool GainMapStripReconstructor::init_jpeg(const uint8_t* data, size_t size, std::vector<uint8_t>* out_exif) {
    impl_.reset();
    if (!data || !size) return false;
    UhdrOwner decoder(uhdr_create_decoder(), uhdr_release_decoder);
    if (!decoder) return false;
    uhdr_compressed_image_t compressed{const_cast<uint8_t*>(data), size, size,
                                       UHDR_CG_UNSPECIFIED, UHDR_CT_UNSPECIFIED, UHDR_CR_FULL_RANGE};
    if (uhdr_dec_set_image(decoder.get(), &compressed).error_code != UHDR_CODEC_OK ||
        uhdr_dec_probe(decoder.get()).error_code != UHDR_CODEC_OK) {
        return false;
    }
    const auto* base = uhdr_dec_get_base_image(decoder.get());
    const auto* map = uhdr_dec_get_gainmap_image(decoder.get());
    const auto* metadata = uhdr_dec_get_gainmap_metadata(decoder.get());
    if (!base || !map || !metadata || !base->data || !base->data_sz || !map->data || !map->data_sz) {
        return false;
    }
    const auto* base_data = static_cast<const uint8_t*>(base->data);
    const size_t base_size = base->data_sz;
    const auto meta = decode_jpeg(base_data, base_size, true, false, 0);
    if (meta.cmyk || !meta.width || !meta.height || !fits_working_image(meta.width, meta.height)) {
        return false;
    }
    if (out_exif) *out_exif = meta.exif;

    const bool apple_map = is_apple_gainmap_jpeg_local(map->data, map->data_sz);
    uhdr_gainmap_metadata_t effective_meta = *metadata;
    auto map_raster = decode_jpeg(static_cast<const uint8_t*>(map->data), map->data_sz, false, false, 0);
    if (map_raster.pixels.empty() || !map_raster.width || !map_raster.height) return false;
    if (apple_map) {
        float boost = 0.f;
        try { boost = apple_gainmap_headroom(meta.exif); } catch (...) { boost = 0.f; }
        if (!std::isfinite(boost) || boost <= 1.f) {
            boost = std::isfinite(metadata->hdr_capacity_max) ? std::max(1.f, metadata->hdr_capacity_max) : 1.f;
        }
        if (boost > 1.f) {
            const double log_boost = std::log(double(boost));
            uint8_t lut[256];
            for (unsigned i = 0; i < 256; ++i) {
                const double lin = std::pow(i / 255.0, 2.2);
                const double code = std::log1p((double(boost) - 1.0) * lin) / log_boost;
                lut[i] = uint8_t(std::lround(std::clamp(code, 0.0, 1.0) * 255.0));
            }
            const size_t count = size_t(map_raster.width) * map_raster.height;
            for (size_t i = 0; i < count; ++i) {
                for (unsigned c = 0; c < 3; ++c) map_raster.pixels[i * 4 + c] = lut[map_raster.pixels[i * 4 + c]];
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

    int base_primary = 1;
    if (!meta.icc.empty()) {
        const uint8_t prefix[] = {'I','C','C','_','P','R','O','F','I','L','E',0,1,1};
        std::vector<uint8_t> tagged(prefix, prefix + sizeof(prefix));
        tagged.insert(tagged.end(), meta.icc.begin(), meta.icc.end());
        base_primary = primary_from_gamut(ultrahdr::IccHelper::readIccColorGamut(tagged.data(), tagged.size()));
    }
    const avifColorPrimaries base_cp = static_cast<avifColorPrimaries>(base_primary);
    avifColorPrimaries alt_cp = base_cp;
    avifRWData alt_icc = AVIF_DATA_EMPTY;
    struct AltIccGuard {
        avifRWData& d;
        ~AltIccGuard() { avifRWDataFree(&d); }
    } alt_guard{alt_icc};
    if (!map_raster.icc.empty()) {
        const uint8_t prefix[] = {'I','C','C','_','P','R','O','F','I','L','E',0,1,1};
        std::vector<uint8_t> tagged(prefix, prefix + sizeof(prefix));
        tagged.insert(tagged.end(), map_raster.icc.begin(), map_raster.icc.end());
        const auto alternate = ultrahdr::IccHelper::readIccColorGamut(tagged.data(), tagged.size());
        if (alternate != UHDR_CG_UNSPECIFIED) alt_cp = static_cast<avifColorPrimaries>(primary_from_gamut(alternate));
        else if (avifRWDataSet(&alt_icc, map_raster.icc.data(), map_raster.icc.size()) != AVIF_RESULT_OK) return false;
    }

    avifGainMap gm{};
    for (unsigned c = 0; c < 3; ++c) {
        if (!avifDoubleToSignedFraction(std::log2(effective_meta.min_content_boost[c]), &gm.gainMapMin[c]) ||
            !avifDoubleToSignedFraction(std::log2(effective_meta.max_content_boost[c]), &gm.gainMapMax[c]) ||
            !avifDoubleToUnsignedFraction(effective_meta.gamma[c], &gm.gainMapGamma[c]) ||
            !avifDoubleToSignedFraction(effective_meta.offset_sdr[c], &gm.baseOffset[c]) ||
            !avifDoubleToSignedFraction(effective_meta.offset_hdr[c], &gm.alternateOffset[c])) return false;
    }
    if (!avifDoubleToUnsignedFraction(std::log2(effective_meta.hdr_capacity_min), &gm.baseHdrHeadroom) ||
        !avifDoubleToUnsignedFraction(std::log2(effective_meta.hdr_capacity_max), &gm.alternateHdrHeadroom)) return false;
    gm.useBaseColorSpace = effective_meta.use_base_cg ? AVIF_TRUE : AVIF_FALSE;
    gm.altColorPrimaries = alt_cp;
    gm.altICC = alt_icc;
    if (!valid_gain_map_metadata(&gm)) return false;

    auto s = std::make_unique<Impl>();
    const float base_head = float(fraction(gm.baseHdrHeadroom));
    const float alt_head = float(fraction(gm.alternateHdrHeadroom));
    if (!std::isfinite(base_head) || !std::isfinite(alt_head)) return false;
    s->hdr_weight = weight(std::max(base_head, alt_head), base_head, alt_head);
    s->sdr_weight = weight(std::min(base_head, alt_head), base_head, alt_head);

    const avifRWData base_icc_view{const_cast<uint8_t*>(meta.icc.data()), meta.icc.size()};
    const bool math_base = gm.useBaseColorSpace || (gm.altColorPrimaries == 2 && !gm.altICC.size);
    const auto math_cp = math_base ? base_cp : gm.altColorPrimaries;
    const auto& math_icc = math_base ? base_icc_view : gm.altICC;
    const auto rendition_cp = base_head >= alt_head ? base_cp : gm.altColorPrimaries;
    const auto& rendition_icc = base_head >= alt_head ? base_icc_view : gm.altICC;
    const auto output_cp = !rendition_icc.size && known(rendition_cp) ? rendition_cp : avifColorPrimaries(AVIF_COLOR_PRIMARIES_BT2020);
    skcms_ICCProfile output_profile{};
    const avifRWData empty = AVIF_DATA_EMPTY;
    if (!profile(math_cp, math_icc, s->math_profile) || !profile(output_cp, empty, output_profile)) return false;
    if (!conversion(s->math_profile, output_profile, s->output_matrix)) return false;
    s->output_identity = is_identity_matrix(s->output_matrix);
    s->icc_source = !meta.icc.empty();
    if (s->icc_source) {
        if (meta.icc.size() > 16u * 1024 * 1024 || !skcms_Parse(meta.icc.data(), meta.icc.size(), &s->source_profile)) return false;
        s->use_icc_lut = build_icc_trc_lut(s->source_profile, s->math_profile, s->icc_trc_lut, s->input_matrix);
    } else if (!profile(base_cp, empty, s->source_profile) || !conversion(s->source_profile, s->math_profile, s->input_matrix)) {
        return false;
    }
    s->input_identity = (!s->icc_source || s->use_icc_lut) && is_identity_matrix(s->input_matrix);
    if (!s->icc_source) {
        const auto eotf = avifTransferCharacteristicsGetGammaToLinearFunction(AVIF_TRANSFER_CHARACTERISTICS_SRGB);
        if (!eotf) return false;
        s->transfer.resize(256);
        for (unsigned i = 0; i < 256; ++i) s->transfer[i] = eotf(i / 255.f);
    }

    const bool gray_map = map_raster.gray ||
        (map_raster.icc.size() >= 20 && !std::memcmp(map_raster.icc.data() + 16, "GRAY", 4));
    s->gw = map_raster.width;
    s->gh = map_raster.height;
    s->codes.width = s->gw;
    s->codes.height = s->gh;
    s->codes.depth = 8;
    s->codes.channels = gray_map ? 1u : 3u;
    s->codes.maximum = 255.f;
    const size_t map_pixels = size_t(s->gw) * s->gh;
    s->codes.u8.resize(map_pixels * s->codes.channels);
    if (gray_map) {
        for (size_t i = 0; i < map_pixels; ++i) s->codes.u8[i] = map_raster.pixels[i * 4];
    } else {
        for (size_t i = 0; i < map_pixels; ++i) {
            s->codes.u8[i * 3 + 0] = map_raster.pixels[i * 4 + 0];
            s->codes.u8[i * 3 + 1] = map_raster.pixels[i * 4 + 1];
            s->codes.u8[i * 3 + 2] = map_raster.pixels[i * 4 + 2];
        }
    }

    s->w = meta.width;
    s->h = meta.height;
    s->opaque = true;
    s->maximum = 255;
    s->native = !s->codes.empty() && s->gw == s->w && s->gh == s->h;
    s->resample = !s->native && !s->codes.empty();
    s->gain_max = 255;
    for (unsigned c = 0; c < 3; ++c) {
        s->lo[c] = float(fraction(gm.gainMapMin[c]));
        s->hi[c] = float(fraction(gm.gainMapMax[c]));
        s->gamma[c] = 1.f / float(fraction(gm.gainMapGamma[c]));
        s->base_offset[c] = float(fraction(gm.baseOffset[c]));
        s->alt_offset[c] = float(fraction(gm.alternateOffset[c]));
        if (!std::isfinite(s->lo[c]) || !std::isfinite(s->hi[c]) || !std::isfinite(s->gamma[c]) ||
            !std::isfinite(s->base_offset[c]) || !std::isfinite(s->alt_offset[c])) return false;
    }
    s->mono_gain = s->codes.channels == 1 &&
                   s->lo[0] == s->lo[1] && s->lo[1] == s->lo[2] &&
                   s->hi[0] == s->hi[1] && s->hi[1] == s->hi[2] &&
                   s->gamma[0] == s->gamma[1] && s->gamma[1] == s->gamma[2];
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
    s->jpeg_stream = std::make_unique<JpegStreamState>();
    if (!s->jpeg_stream->start(base_data, base_size)) return false;
    s->uhdr = std::move(decoder);
    s->jpeg_mode = true;
    impl_ = std::move(s);
    return true;
}

unsigned GainMapStripReconstructor::width() const { return impl_ ? impl_->w : 0; }
unsigned GainMapStripReconstructor::height() const { return impl_ ? impl_->h : 0; }
bool GainMapStripReconstructor::is_opaque() const { return impl_ ? impl_->opaque : false; }
uhdr_color_gamut_t GainMapStripReconstructor::gamut() const { return impl_ ? impl_->gamut : UHDR_CG_BT_709; }

bool GainMapStripReconstructor::init_jxl(const uint8_t* data, size_t size, std::vector<uint8_t>* out_exif) {
    impl_.reset();
    if (!data || size < 12 || std::memcmp(data, "\0\0\0\x0cJXL \r\n\x87\n", 12)) return false;

    // 1. Extract and parse jhgm box.
    std::vector<uint8_t> box;
    {
        auto box_dec = JxlDecoderMake(nullptr);
        if (!box_dec || JxlDecoderSetDecompressBoxes(box_dec.get(), JXL_TRUE) != JXL_DEC_SUCCESS ||
            JxlDecoderSubscribeEvents(box_dec.get(), JXL_DEC_BOX | JXL_DEC_BOX_COMPLETE) != JXL_DEC_SUCCESS) {
            return false;
        }
        JxlDecoderSetInput(box_dec.get(), data, size);
        JxlDecoderCloseInput(box_dec.get());
        bool collecting = false;
        bool got_box = false;
        for (;;) {
            const auto st = JxlDecoderProcessInput(box_dec.get());
            if (st == JXL_DEC_BOX) {
                JxlBoxType type{};
                if (JxlDecoderGetBoxType(box_dec.get(), type, JXL_TRUE) == JXL_DEC_SUCCESS && !std::memcmp(type, "jhgm", 4)) {
                    box.resize(64u * 1024u);
                    collecting = JxlDecoderSetBoxBuffer(box_dec.get(), box.data(), box.size()) == JXL_DEC_SUCCESS;
                }
            } else if (st == JXL_DEC_BOX_NEED_MORE_OUTPUT && collecting) {
                const size_t used = box.size() - JxlDecoderReleaseBoxBuffer(box_dec.get());
                if (box.size() >= 64u * 1024u * 1024u) return false;
                box.resize(box.size() * 2u);
                collecting = JxlDecoderSetBoxBuffer(box_dec.get(), box.data() + used, box.size() - used) == JXL_DEC_SUCCESS;
                if (!collecting) return false;
            } else if (st == JXL_DEC_BOX_COMPLETE && collecting) {
                box.resize(box.size() - JxlDecoderReleaseBoxBuffer(box_dec.get()));
                got_box = !box.empty();
                break;
            } else if (st == JXL_DEC_SUCCESS || st == JXL_DEC_ERROR || st == JXL_DEC_NEED_MORE_INPUT) {
                break;
            }
        }
        if (!got_box) return false;
    }

    JxlGainMapBundle bundle{};
    size_t bytes_read = 0;
    if (!JxlGainMapReadBundle(&bundle, box.data(), box.size(), &bytes_read) || bytes_read > box.size()) return false;
    if (!bundle.gain_map || bundle.gain_map_size < 2 || !bundle.gain_map_metadata || !bundle.gain_map_metadata_size) return false;
    std::vector<uint8_t> meta_bytes(bundle.gain_map_metadata, bundle.gain_map_metadata + bundle.gain_map_metadata_size);
    ultrahdr::uhdr_gainmap_metadata_frac gm_meta{};
    if (ultrahdr::uhdr_gainmap_metadata_frac::decodeGainmapMetadata(meta_bytes, &gm_meta).error_code != UHDR_CODEC_OK) return false;
    if (!gm_meta.baseHdrHeadroomD || !gm_meta.alternateHdrHeadroomD) return false;
    for (unsigned c = 0; c < 3; ++c) {
        if (!gm_meta.gainMapMinD[c] || !gm_meta.gainMapMaxD[c] || !gm_meta.gainMapGammaD[c] ||
            !gm_meta.gainMapGammaN[c] || !gm_meta.baseOffsetD[c] || !gm_meta.alternateOffsetD[c]) return false;
    }

    // 2. Decode base JXL into compact integer pixels (u8/u16, 3ch if opaque else 4ch).
    auto s = std::make_unique<Impl>();
    auto runner = JxlResizableParallelRunnerMake(nullptr);
    auto dec = JxlDecoderMake(nullptr);
    if (!dec || !runner) return false;
    const auto* cms = JxlGetDefaultCms();
    if (cms) JxlDecoderSetCms(dec.get(), *cms);
    JxlDecoderSetUnpremultiplyAlpha(dec.get(), JXL_TRUE);
    JxlDecoderSetParallelRunner(dec.get(), JxlResizableParallelRunner, runner.get());
    if (JxlDecoderSubscribeEvents(dec.get(), JXL_DEC_BASIC_INFO | JXL_DEC_COLOR_ENCODING | JXL_DEC_FULL_IMAGE) != JXL_DEC_SUCCESS) return false;
    JxlDecoderSetInput(dec.get(), data, size);
    JxlDecoderCloseInput(dec.get());

    JxlBasicInfo info{};
    JxlColorEncoding color{};
    bool structured = false, complete = false, sixteen = false;
    std::vector<uint8_t> base_icc;
    JxlPixelFormat fmt{};
    for (;;) {
        const auto st = JxlDecoderProcessInput(dec.get());
        if (st == JXL_DEC_BASIC_INFO) {
            if (JxlDecoderGetBasicInfo(dec.get(), &info) != JXL_DEC_SUCCESS ||
                info.have_animation || info.exponent_bits_per_sample > 0 || info.bits_per_sample > 16 ||
                !fits_working_image(info.xsize, info.ysize)) {
                return false;
            }
            for (unsigned i = 0; i < info.num_extra_channels; ++i) {
                JxlExtraChannelInfo extra{};
                if (JxlDecoderGetExtraChannelInfo(dec.get(), i, &extra) != JXL_DEC_SUCCESS) return false;
                if (extra.type == JXL_CHANNEL_BLACK) return false;
            }
            s->w = info.xsize;
            s->h = info.ysize;
            s->opaque = (info.alpha_bits == 0);
            s->jxl_base_channels = s->opaque ? 3u : 4u;
            sixteen = (info.bits_per_sample > 8);
            s->maximum = sixteen ? 65535u : 255u;
            fmt = {s->jxl_base_channels, sixteen ? JXL_TYPE_UINT16 : JXL_TYPE_UINT8, JXL_NATIVE_ENDIAN, 0};
            JxlResizableParallelRunnerSetThreads(runner.get(),
                std::min<size_t>(JxlResizableParallelRunnerSuggestThreads(s->w, s->h), hdr_pixel_jobs(size_t(s->w) * s->h)));
        } else if (st == JXL_DEC_COLOR_ENCODING) {
            structured = JxlDecoderGetColorAsEncodedProfile(dec.get(), JXL_COLOR_PROFILE_TARGET_ORIGINAL, &color) == JXL_DEC_SUCCESS;
            if (!structured) {
                size_t icc_sz = 0;
                if (JxlDecoderGetICCProfileSize(dec.get(), JXL_COLOR_PROFILE_TARGET_ORIGINAL, &icc_sz) != JXL_DEC_SUCCESS ||
                    !icc_sz || icc_sz > 16u * 1024u * 1024u) {
                    return false;
                }
                base_icc.resize(icc_sz);
                if (JxlDecoderGetColorAsICCProfile(dec.get(), JXL_COLOR_PROFILE_TARGET_ORIGINAL, base_icc.data(), base_icc.size()) != JXL_DEC_SUCCESS) {
                    return false;
                }
                if (!info.uses_original_profile &&
                    JxlDecoderSetOutputColorProfile(dec.get(), nullptr, base_icc.data(), base_icc.size()) != JXL_DEC_SUCCESS) {
                    return false;
                }
            } else {
                // Only fast-path standard SDR transfers; let float/PQ/HLG fall back to decode_jxl_impl.
                if (color.transfer_function != JXL_TRANSFER_FUNCTION_SRGB &&
                    color.transfer_function != JXL_TRANSFER_FUNCTION_709 &&
                    color.transfer_function != JXL_TRANSFER_FUNCTION_LINEAR) {
                    return false;
                }
                if (color.color_space == JXL_COLOR_SPACE_GRAY) return false;
            }
        } else if (st == JXL_DEC_NEED_IMAGE_OUT_BUFFER) {
            size_t count = 0;
            if (JxlDecoderImageOutBufferSize(dec.get(), &fmt, &count) != JXL_DEC_SUCCESS) return false;
            if (sixteen) {
                s->jxl_base_u16.resize(count / 2);
                if (JxlDecoderSetImageOutBuffer(dec.get(), &fmt, s->jxl_base_u16.data(), count) != JXL_DEC_SUCCESS) return false;
            } else {
                s->jxl_base_u8.resize(count);
                if (JxlDecoderSetImageOutBuffer(dec.get(), &fmt, s->jxl_base_u8.data(), count) != JXL_DEC_SUCCESS) return false;
            }
        } else if (st == JXL_DEC_FULL_IMAGE) {
            complete = true;
            break;
        } else if (st == JXL_DEC_SUCCESS || st == JXL_DEC_ERROR || st == JXL_DEC_NEED_MORE_INPUT) {
            break;
        }
    }
    if (!complete) return false;
    dec.reset();
    runner.reset();

    if (out_exif) {
        jxl_exif_orientation(data, size, out_exif);
    }

    avifColorPrimaries base_cp = AVIF_COLOR_PRIMARIES_BT709;
    avifTransferCharacteristics base_tc = AVIF_TRANSFER_CHARACTERISTICS_SRGB;
    if (structured) {
        if (color.primaries == JXL_PRIMARIES_2100) base_cp = AVIF_COLOR_PRIMARIES_BT2020;
        else if (color.primaries == JXL_PRIMARIES_P3) base_cp = AVIF_COLOR_PRIMARIES_SMPTE432;
        else if (color.primaries == JXL_PRIMARIES_SRGB) base_cp = AVIF_COLOR_PRIMARIES_BT709;
        else return false;
        if (color.transfer_function == JXL_TRANSFER_FUNCTION_709) base_tc = AVIF_TRANSFER_CHARACTERISTICS_BT709;
        else if (color.transfer_function == JXL_TRANSFER_FUNCTION_LINEAR) base_tc = AVIF_TRANSFER_CHARACTERISTICS_LINEAR;
        else base_tc = AVIF_TRANSFER_CHARACTERISTICS_SRGB;
    }

    avifGainMap gm{};
    gm.useBaseColorSpace = gm_meta.useBaseColorSpace ? AVIF_TRUE : AVIF_FALSE;
    gm.baseHdrHeadroom = {gm_meta.baseHdrHeadroomN, gm_meta.baseHdrHeadroomD};
    gm.alternateHdrHeadroom = {gm_meta.alternateHdrHeadroomN, gm_meta.alternateHdrHeadroomD};
    for (unsigned c = 0; c < 3; ++c) {
        gm.gainMapMin[c] = {gm_meta.gainMapMinN[c], gm_meta.gainMapMinD[c]};
        gm.gainMapMax[c] = {gm_meta.gainMapMaxN[c], gm_meta.gainMapMaxD[c]};
        gm.gainMapGamma[c] = {gm_meta.gainMapGammaN[c], gm_meta.gainMapGammaD[c]};
        gm.baseOffset[c] = {gm_meta.baseOffsetN[c], gm_meta.baseOffsetD[c]};
        gm.alternateOffset[c] = {gm_meta.alternateOffsetN[c], gm_meta.alternateOffsetD[c]};
    }
    gm.altColorPrimaries = base_cp;
    if (bundle.has_color_encoding) {
        const auto& ce = bundle.color_encoding;
        if (ce.primaries == JXL_PRIMARIES_2100) gm.altColorPrimaries = AVIF_COLOR_PRIMARIES_BT2020;
        else if (ce.primaries == JXL_PRIMARIES_P3) gm.altColorPrimaries = AVIF_COLOR_PRIMARIES_SMPTE432;
        else if (ce.primaries == JXL_PRIMARIES_SRGB) gm.altColorPrimaries = AVIF_COLOR_PRIMARIES_BT709;
    }
    if (!valid_gain_map_metadata(&gm)) return false;

    const float base_head = float(fraction(gm.baseHdrHeadroom));
    const float alt_head = float(fraction(gm.alternateHdrHeadroom));
    if (!std::isfinite(base_head) || !std::isfinite(alt_head)) return false;
    s->hdr_weight = weight(std::max(base_head, alt_head), base_head, alt_head);
    s->sdr_weight = weight(std::min(base_head, alt_head), base_head, alt_head);

    const avifRWData base_icc_view{base_icc.data(), base_icc.size()};
    const avifRWData empty = AVIF_DATA_EMPTY;
    const bool math_base = gm.useBaseColorSpace || (gm.altColorPrimaries == 2 && !gm.altICC.size);
    const auto math_cp = math_base ? base_cp : gm.altColorPrimaries;
    const auto& math_icc = math_base ? base_icc_view : gm.altICC;
    const auto rendition_cp = base_head >= alt_head ? base_cp : gm.altColorPrimaries;
    const auto& rendition_icc = base_head >= alt_head ? base_icc_view : gm.altICC;
    const auto output_cp = !rendition_icc.size && known(rendition_cp) ? rendition_cp : avifColorPrimaries(AVIF_COLOR_PRIMARIES_BT2020);
    skcms_ICCProfile output_profile{};
    if (!profile(math_cp, math_icc, s->math_profile) || !profile(output_cp, empty, output_profile)) return false;
    if (!conversion(s->math_profile, output_profile, s->output_matrix)) return false;
    s->output_identity = is_identity_matrix(s->output_matrix);
    s->icc_source = !base_icc.empty();
    if (s->icc_source) {
        if (!skcms_Parse(base_icc.data(), base_icc.size(), &s->source_profile)) return false;
        if (!sixteen) s->use_icc_lut = build_icc_trc_lut(s->source_profile, s->math_profile, s->icc_trc_lut, s->input_matrix);
    } else if (!profile(base_cp, empty, s->source_profile) || !conversion(s->source_profile, s->math_profile, s->input_matrix)) {
        return false;
    }
    s->input_identity = (!s->icc_source || s->use_icc_lut) && is_identity_matrix(s->input_matrix);
    if (!s->icc_source) {
        const auto eotf = avifTransferCharacteristicsGetGammaToLinearFunction(base_tc);
        if (!eotf) return false;
        s->transfer.resize(s->maximum + 1);
        for (unsigned i = 0; i <= s->maximum; ++i) s->transfer[i] = eotf(i / float(s->maximum));
    }

    // 3. Decode nested jhgm gain-map codestream directly into CompactGainCodes.
    if (s->hdr_weight != 0.f || s->sdr_weight != 0.f) {
        auto gm_dec = JxlDecoderMake(nullptr);
        if (!gm_dec || JxlDecoderSubscribeEvents(gm_dec.get(), JXL_DEC_BASIC_INFO | JXL_DEC_FULL_IMAGE) != JXL_DEC_SUCCESS) return false;
        JxlDecoderSetInput(gm_dec.get(), bundle.gain_map, bundle.gain_map_size);
        JxlDecoderCloseInput(gm_dec.get());
        JxlBasicInfo gm_info{};
        JxlPixelFormat gm_fmt{};
        bool gm_ok = false, gm_sixteen = false;
        for (;;) {
            const auto st = JxlDecoderProcessInput(gm_dec.get());
            if (st == JXL_DEC_BASIC_INFO) {
                if (JxlDecoderGetBasicInfo(gm_dec.get(), &gm_info) != JXL_DEC_SUCCESS ||
                    !gm_info.xsize || !gm_info.ysize || !fits_working_image(gm_info.xsize, gm_info.ysize) ||
                    gm_info.have_animation || gm_info.exponent_bits_per_sample > 0 || gm_info.bits_per_sample > 16 ||
                    (gm_info.num_color_channels != 1 && gm_info.num_color_channels != 3)) {
                    return false;
                }
                s->gw = gm_info.xsize;
                s->gh = gm_info.ysize;
                gm_sixteen = (gm_info.bits_per_sample > 8);
                s->codes.width = s->gw;
                s->codes.height = s->gh;
                s->codes.channels = gm_info.num_color_channels;
                s->codes.depth = gm_sixteen ? 16u : 8u;
                s->gain_max = gm_sixteen ? 65535u : 255u;
                s->codes.maximum = float(s->gain_max);
                gm_fmt = {gm_info.num_color_channels, gm_sixteen ? JXL_TYPE_UINT16 : JXL_TYPE_UINT8, JXL_NATIVE_ENDIAN, 0};
                const size_t n = size_t(s->gw) * s->gh * gm_info.num_color_channels;
                if (gm_sixteen) s->codes.u16.resize(n);
                else s->codes.u8.resize(n);
            } else if (st == JXL_DEC_NEED_IMAGE_OUT_BUFFER) {
                void* dst = gm_sixteen ? static_cast<void*>(s->codes.u16.data()) : static_cast<void*>(s->codes.u8.data());
                const size_t bytes = (gm_sixteen ? s->codes.u16.size() * 2 : s->codes.u8.size());
                if (JxlDecoderSetImageOutBuffer(gm_dec.get(), &gm_fmt, dst, bytes) != JXL_DEC_SUCCESS) return false;
            } else if (st == JXL_DEC_FULL_IMAGE) {
                gm_ok = true;
                break;
            } else if (st == JXL_DEC_ERROR || st == JXL_DEC_NEED_MORE_INPUT || st == JXL_DEC_SUCCESS) {
                break;
            }
        }
        if (!gm_ok) return false;
    }

    s->native = !s->codes.empty() && s->gw == s->w && s->gh == s->h;
    s->resample = !s->native && !s->codes.empty();
    for (unsigned c = 0; c < 3; ++c) {
        s->lo[c] = float(fraction(gm.gainMapMin[c]));
        s->hi[c] = float(fraction(gm.gainMapMax[c]));
        s->gamma[c] = 1.f / float(fraction(gm.gainMapGamma[c]));
        s->base_offset[c] = float(fraction(gm.baseOffset[c]));
        s->alt_offset[c] = float(fraction(gm.alternateOffset[c]));
        if (!std::isfinite(s->lo[c]) || !std::isfinite(s->hi[c]) || !std::isfinite(s->gamma[c]) ||
            !std::isfinite(s->base_offset[c]) || !std::isfinite(s->alt_offset[c])) return false;
    }
    s->mono_gain = s->codes.channels == 1 &&
                   s->lo[0] == s->lo[1] && s->lo[1] == s->lo[2] &&
                   s->hi[0] == s->hi[1] && s->hi[1] == s->hi[2] &&
                   s->gamma[0] == s->gamma[1] && s->gamma[1] == s->gamma[2];
    auto build_boost = [&](unsigned c, float wgt, std::vector<float>& table) {
        if (!s->native || wgt == 0.f) return;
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
    s->jxl_mode = true;
    impl_ = std::move(s);
    return true;
}

bool GainMapStripReconstructor::reconstruct_strip(unsigned y0, unsigned rows,
                                                  std::vector<float>& hdr_strip,
                                                  std::vector<float>* sdr_strip) const {
    if (!impl_ || !rows || y0 >= impl_->h || rows > impl_->h - y0) return false;
    if (!impl_->jpeg_mode && !impl_->jxl_mode && !impl_->image) return false;
    const auto& s = *impl_;
    const size_t strip_pixels = size_t(s.w) * rows;
    hdr_strip.resize(strip_pixels * 4);
    if (sdr_strip) sdr_strip->resize(strip_pixels * 4);

    const unsigned jobs = hdr_pixel_jobs(strip_pixels);
    if (s.jxl_mode) {
        const unsigned ch = s.jxl_base_channels;
        const bool sixteen = !s.jxl_base_u16.empty();
        const float inv_max = 1.f / float(s.maximum);
        hdr_parallel_pixels(rows, jobs, [&](size_t begin, size_t end, unsigned) {
            for (unsigned dy = unsigned(begin); dy < end; ++dy) {
                const size_t src_row = size_t(y0 + dy) * s.w * ch;
                const size_t dst_row = size_t(dy) * s.w * 4;
                for (unsigned x = 0; x < s.w; ++x) {
                    const size_t si = src_row + size_t(x) * ch;
                    auto* p = hdr_strip.data() + dst_row + size_t(x) * 4;
                    if (sixteen) {
                        const uint16_t* sp = s.jxl_base_u16.data() + si;
                        if (s.icc_source) {
                            p[0] = sp[0] * inv_max;
                            p[1] = sp[1] * inv_max;
                            p[2] = sp[2] * inv_max;
                        } else {
                            p[0] = s.transfer[sp[0]];
                            p[1] = s.transfer[sp[1]];
                            p[2] = s.transfer[sp[2]];
                            if (!s.input_identity) convert(s.input_matrix, p);
                        }
                        p[3] = (ch == 4) ? sp[3] * inv_max : 1.f;
                    } else {
                        const uint8_t* sp = s.jxl_base_u8.data() + si;
                        if (s.use_icc_lut) {
                            p[0] = s.icc_trc_lut[0][sp[0]];
                            p[1] = s.icc_trc_lut[1][sp[1]];
                            p[2] = s.icc_trc_lut[2][sp[2]];
                            if (!s.input_identity) convert(s.input_matrix, p);
                        } else if (s.icc_source) {
                            p[0] = sp[0] * inv_max;
                            p[1] = sp[1] * inv_max;
                            p[2] = sp[2] * inv_max;
                        } else {
                            p[0] = s.transfer[sp[0]];
                            p[1] = s.transfer[sp[1]];
                            p[2] = s.transfer[sp[2]];
                            if (!s.input_identity) convert(s.input_matrix, p);
                        }
                        p[3] = (ch == 4) ? sp[3] * inv_max : 1.f;
                    }
                }
            }
        });
    } else if (s.jpeg_mode) {
        s.jpeg_strip.resize(strip_pixels * 4);
        s.jpeg_skip_row.resize(size_t(s.w) * 4);
        if (!s.jpeg_stream->read_rows(y0, rows, s.w, s.jpeg_strip.data(), s.jpeg_skip_row.data())) {
            return false;
        }
        const uint8_t* src_px = s.jpeg_strip.data();
        hdr_parallel_pixels(rows, jobs, [&](size_t begin, size_t end, unsigned) {
            for (unsigned dy = unsigned(begin); dy < end; ++dy) {
                for (unsigned x = 0; x < s.w; ++x) {
                    const size_t idx = (size_t(dy) * s.w + x) * 4;
                    auto* p = hdr_strip.data() + idx;
                    const uint8_t* sp = src_px + idx;
                    if (s.use_icc_lut) {
                        p[0] = s.icc_trc_lut[0][sp[0]];
                        p[1] = s.icc_trc_lut[1][sp[1]];
                        p[2] = s.icc_trc_lut[2][sp[2]];
                        if (!s.input_identity) convert(s.input_matrix, p);
                    } else if (s.icc_source) {
                        p[0] = sp[0] / 255.f;
                        p[1] = sp[1] / 255.f;
                        p[2] = sp[2] / 255.f;
                    } else {
                        p[0] = s.transfer[sp[0]];
                        p[1] = s.transfer[sp[1]];
                        p[2] = s.transfer[sp[2]];
                        if (!s.input_identity) convert(s.input_matrix, p);
                    }
                    p[3] = 1.f;
                }
            }
        });
    } else {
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
        hdr_parallel_pixels(rows, jobs, [&](size_t begin, size_t end, unsigned) {
            for (unsigned dy = unsigned(begin); dy < end; ++dy) {
                for (unsigned x = 0; x < s.w; ++x) {
                    auto* p = hdr_strip.data() + (size_t(dy) * s.w + x) * 4;
                    if (s.use_icc_lut) {
                        for (unsigned c = 0; c < 3; ++c) p[c] = s.icc_trc_lut[c][base.code(x, skip_top + dy, c)];
                    } else {
                        for (unsigned c = 0; c < 3; ++c) {
                            p[c] = s.icc_source ? base.code(x, skip_top + dy, c) / float(s.maximum)
                                                : s.transfer[base.code(x, skip_top + dy, c)];
                        }
                    }
                    p[3] = base.code(x, skip_top + dy, 3) / float(s.maximum);
                    if (!s.icc_source) {
                        if (s.hlg) {
                            const float scene_y = (s.hlg_coeffs[0] * p[0] + s.hlg_coeffs[1] * p[1] + s.hlg_coeffs[2] * p[2]) / 12.f;
                            const float scale = std::pow(std::max(scene_y, 0.f), .2f) * 1000.f / (12.f * 203.f);
                            for (unsigned c = 0; c < 3; ++c) p[c] *= scale;
                        }
                        if (!s.input_identity) convert(s.input_matrix, p);
                    } else if (s.use_icc_lut && !s.input_identity) {
                        convert(s.input_matrix, p);
                    }
                }
            }
        });
    }
    if (s.icc_source && !s.use_icc_lut && !transform_linear_rgba(hdr_strip.data(), strip_pixels, s.source_profile, s.math_profile)) {
        return false;
    }

    std::atomic_bool valid{true};
    hdr_parallel_pixels(rows, jobs, [&](size_t begin, size_t end, unsigned) {
        for (unsigned dy = unsigned(begin); dy < end; ++dy) {
            const unsigned y = y0 + dy;
            const auto row = s.resample ? gain_coordinate(y, s.gh, s.h) : GainCoordinate{};
            const size_t row0 = row.first * size_t(s.gw), row1 = row.second * size_t(s.gw);
            for (unsigned x = 0; x < s.w; ++x) {
                const size_t strip_at = (size_t(dy) * s.w + x) * 4;
                const size_t pixel_index = size_t(y) * s.w + x;
                auto* p = hdr_strip.data() + strip_at;
                float encoded[3]{};
                float encoded_mono = 0.f;
                unsigned code_index[3]{};
                if (s.native) {
                    if (s.mono_gain) {
                        code_index[0] = code_index[1] = code_index[2] = s.codes.external
                            ? unsigned(std::lround(s.codes.at(pixel_index, 0) * s.gain_max))
                            : s.codes.raw(pixel_index, 0);
                    } else {
                        for (unsigned c = 0; c < 3; ++c) {
                            code_index[c] = s.codes.external
                                ? unsigned(std::lround(s.codes.at(pixel_index, c) * s.gain_max))
                                : s.codes.raw(pixel_index, c);
                        }
                    }
                } else if (s.resample) {
                    if (s.mono_gain) encoded_mono = sample_mono(s.codes, row0, row1, s.columns[x], row.fraction);
                    else sample(s.codes, row0, row1, s.columns[x], row.fraction, encoded);
                }
                const float mono_curved = s.mono_gain && s.resample ? (s.gamma[0] == 1.f ? encoded_mono : std::pow(encoded_mono, s.gamma[0])) : 0.f;
                const float mono_log = s.mono_gain && s.resample ? (s.lo[0] + (s.hi[0] - s.lo[0]) * mono_curved) : 0.f;
                auto apply = [&](float wgt, float* out, const std::vector<float>* boost) {
                    if (wgt == 0.f) {
                        out[0] = p[0]; out[1] = p[1]; out[2] = p[2];
                    } else if (s.native) {
                        for (unsigned c = 0; c < 3; ++c) out[c] = (p[c] + s.base_offset[c]) * boost[c][code_index[c]] - s.alt_offset[c];
                    } else if (s.mono_gain) {
                        const float mult = std::exp2(mono_log * wgt);
                        for (unsigned c = 0; c < 3; ++c) out[c] = (p[c] + s.base_offset[c]) * mult - s.alt_offset[c];
                    } else {
                        for (unsigned c = 0; c < 3; ++c) {
                            const float curved = s.gamma[c] == 1.f ? encoded[c] : std::pow(encoded[c], s.gamma[c]);
                            out[c] = (p[c] + s.base_offset[c]) * std::exp2((s.lo[c] + (s.hi[c] - s.lo[c]) * curved) * wgt) - s.alt_offset[c];
                        }
                    }
                    if (!s.output_identity) convert(s.output_matrix, out);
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
