#pragma once
#include "hdr_encode.h"
#include "ultrahdr/icc.h"
#include <cstring>

namespace still_gamma {
using Gamma = jxrc::SdrVideoGamma;

inline int cicp(Gamma gamma) {
    // Pure 2.4 has no CICP transfer ID. Use the ICC curve alone.
    return gamma==Gamma::gamma24 ? 2 : gamma==Gamma::gamma22 ? 4 : gamma==Gamma::rec709 ? 1 : 13;
}

inline float encode(float value,Gamma gamma) {
    return gamma==Gamma::srgb ? srgb_oetf(value) : jxrc::sdr_video_oetf(value,gamma);
}

inline uint8_t byte(float value,Gamma gamma) {
    return gamma==Gamma::srgb ? linear_to_srgb_u8(value) : uint8_t(encode(value,gamma)*255.f+.5f);
}

// Keep libultrahdr's D50-adapted colorants and JPEG APP2 wrapper. Its SDR
// profiles contain three type-4 parametric curves, in ICC big-endian s15Fixed16.
inline std::shared_ptr<ultrahdr::DataStruct> profile(uhdr_color_gamut_t gamut,Gamma gamma) {
    auto result=ultrahdr::IccHelper::writeIccProfile(UHDR_CT_SRGB,gamut);
    if(!result||gamma==Gamma::srgb)return result;
    const size_t prefix=ultrahdr::kICCIdentifierSize;
    if(result->getLength()<prefix+132)return {};
    auto* data=static_cast<uint8_t*>(result->getData())+prefix;
    const size_t size=result->getLength()-prefix;
    auto read=[](const uint8_t* p){return (uint32_t(p[0])<<24)|(uint32_t(p[1])<<16)|(uint32_t(p[2])<<8)|p[3];};
    const auto count=read(data+128);
    if(count>(size-132)/12)return {};
    const double alpha=1.09929682680944;
    const bool rec=gamma==Gamma::rec709;
    const double params[]={rec?1./.45:gamma==Gamma::gamma22?2.2:2.4,rec?1./alpha:1.,
        rec?(alpha-1.)/alpha:0.,rec?1./4.5:0.,rec?4.5*.0180539685:0.,0.,0.};
    unsigned curves=0;
    for(size_t i=0;i<count;++i) {
        auto* tag=data+132+12*i;
        const size_t offset=read(tag+4),length=read(tag+8);
        if(offset>size||length>size-offset)return {};
        auto* p=data+offset;
        if(!std::memcmp(tag,"desc",4)&&length>=28&&!std::memcmp(p,"mluc",4)) {
            const char* label=rec?"BT.709":gamma==Gamma::gamma22?"Gamma 2.2":"Gamma 2.4";
            const std::string name=std::string(gamut==UHDR_CG_BT_709?"BT.709":gamut==UHDR_CG_DISPLAY_P3?"P3 D65":"BT.2020")+" / "+label;
            const size_t text=read(p+24),bytes=read(p+20);
            if(text>length||bytes>length-text)return {};
            for(size_t j=0;j<bytes/2;++j)p[text+2*j+1]=j<name.size()?name[j]:' ';
        }
        if(std::memcmp(tag+1,"TRC",3))continue;
        if(length!=40||std::memcmp(p,"para",4)||p[9]!=4)return {};
        for(unsigned j=0;j<7;++j) {
            const auto fixed=uint32_t(std::lround(params[j]*65536.));
            for(unsigned k=0;k<4;++k)p[12+4*j+k]=uint8_t(fixed>>(24-8*k));
        }
        ++curves;
    }
    return curves==3?result:nullptr;
}
}
