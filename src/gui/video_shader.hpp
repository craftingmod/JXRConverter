#pragma once
// Adapted from SKIV's SDR export path (src/utility/image.cpp and
// include/utility/image.h). Copyright (c) 2024 Aemony.
// Copyright 2024 Andon "Kaldaien" Coleman (tone_mapping.hlsli).
//
// Permission is hereby granted, free of charge, to any person obtaining a copy
// of this software and associated documentation files (the "Software"), to
// deal in the Software without restriction, including without limitation the
// rights to use, copy, modify, merge, publish, distribute, sublicense, and/or
// sell copies of the Software, and to permit persons to whom the Software is
// furnished to do so, subject to the following conditions:
//
// The above copyright notice and this permission notice shall be included in
// all copies or substantial portions of the Software.
//
// THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
// IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
// FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL
// THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
// LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING
// FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS
// IN THE SOFTWARE.

#include "jxrc/converter.hpp"
#include <QByteArray>
#include <cmath>

namespace jxrc::gui {
// FFmpeg libplacebo MAIN receives non-linear RGB after the source YUV matrix.
// Both hooks share the transfer and curve functions. Light is in nits.
inline QByteArray videoShader(const Options& o,SdrVideoGamma gamma,bool hlg) {
    using Mapper=SdrToneMapper;
    const bool manual=o.sdr_tone_mapper==Mapper::skiv_manual;
    const bool piecewise=o.sdr_tone_mapper==Mapper::skiv_custom;
    const bool automatic=(manual||piecewise)&&(o.sdr_auto_shoulder||o.sdr_auto_hdr_threshold);
    QByteArray common;
    auto define=[&](const char* key,double value) {
        common+="#define "+QByteArray(key)+" "+QByteArray::number(value,'f',8)+"\n";
    };
    define("gainEV",std::exp2(o.exposure));
    define("lightCap",o.sdr_auto_hdr_range||!(manual||piecewise)?10000:o.sdr_hdr_range_nits);
    define("fixedKnee",o.sdr_shoulder);
    define("abl",automatic?o.sdr_threshold_abl_stops:0);
    define("shadows",manual?o.sdr_shadows:0);
    define("midtones",manual?o.sdr_midtones:0);
    define("highlights",manual?o.sdr_highlights:0);
    auto flag=[&](const char* key,bool value) {
        common+="#define "+QByteArray(key)+(value?" 1\n":" 0\n");
    };
    flag("HLG_INPUT",hlg);
    flag("STOCK",o.sdr_tone_mapper==Mapper::skiv);
#ifdef JXRC_ENABLE_GPL
    flag("MPCVR",o.sdr_tone_mapper==Mapper::mpcvr);
#else
    flag("MPCVR",false);
#endif
    flag("MANUAL",manual);
    const bool local=manual&&o.sdr_curve_mode!=SdrCurveMode::full_range&&(o.sdr_shadows||o.sdr_midtones||o.sdr_highlights);
    flag("LOCAL_ZONES",local);
    flag("LOWER_ZONES",local&&o.sdr_curve_mode==SdrCurveMode::piecewise_sdr);
    flag("MAXIMUM",manual&&(o.sdr_color_mapping==SdrColorMapping::max_rgb||o.sdr_color_mapping==SdrColorMapping::per_channel));
    flag("ICTCP",manual&&o.sdr_color_mapping==SdrColorMapping::ictcp);
    flag("PER_CHANNEL",manual&&o.sdr_color_mapping==SdrColorMapping::per_channel);
    flag("AUTO_THRESHOLD",automatic);
    flag("ADAPTIVE",automatic&&o.sdr_auto_shoulder);
    flag("CODES",o.sdr_shoulder_gamma.has_value());
    flag("ROLLOFF",piecewise&&o.sdr_auto_tone_curve);
    flag("DETAIL",o.sdr_auto_tone_mode==SdrAutoToneMode::preserve_details);
    flag("SRGB",gamma==SdrVideoGamma::srgb);
    define("powerGamma",gamma==SdrVideoGamma::gamma22?2.2:gamma==SdrVideoGamma::gamma24?2.4:0.);
    common+=R"glsl(
const vec3 weights=vec3(.2627,.678,.0593);
const mat3 to709=mat3(1.66049,-.12455,-.01815,-.58764,1.1329,-.10058,-.07285,-.00835,1.11873);
float maximum(vec3 v) {return max(v.r,max(v.g,v.b));}
vec3 pqDecode(vec3 x) {
    vec3 t=pow(clamp(x,0.,1.),vec3(32./2523.));
    return 10000.*pow(max(t-.8359375,0.)/(18.8515625-18.6875*t),vec3(16384./2610.));
}
vec3 pqEncode(vec3 x) {
    vec3 t=pow(clamp(x/10000.,0.,1.),vec3(2610./16384.));
    return pow((.8359375+18.8515625*t)/(1.+18.6875*t),vec3(2523./32.));
}
float pq(float n) {return pqEncode(vec3(n)).x;}
vec3 decodeLight(vec3 v) {
#if HLG_INPUT
    v=clamp(v,0.,1.);
    vec3 scene=mix(v*v/3.,(exp((v-.55991073)/.17883277)+.28466892)/12.,greaterThan(v,vec3(.5)));
    return gainEV*1000.*scene*pow(dot(weights,scene),.2);
#else
    return gainEV*pqDecode(v);
#endif
}
float encodeCode(float x) {
    x=clamp(x,0.,1.);
#if SRGB
    return x<.0031308?12.92*x:1.055*pow(x,1./2.4)-.055;
#else
    if(powerGamma>0.)return pow(x,1./max(powerGamma,1.));
    return x<.01805397?4.5*x:1.09929683*pow(x,.45)-.09929683;
#endif
}
float decodeCode(float x) {
#if SRGB
    return x<.04045?x/12.92:pow((x+.055)/1.055,2.4);
#else
    if(powerGamma>0.)return pow(x,powerGamma);
    return x<.08124286?x/4.5:pow((x+.09929683)/1.09929683,1./.45);
#endif
}
float metric(vec3 rgb) {
#if MAXIMUM
    return maximum(rgb);
#else
    return dot(weights,rgb);
#endif
}
float roll(float x,float span) {
#if ROLLOFF
    float start=pq(203.)+.75*span;
    float excess=max(x-start,0.);
    return min(start,x)+excess/(1.+2.*excess/span);
#else
    return x;
#endif
}
float intensity(float x,float peak) {
    float w=pq(120.);
    return pow(x,1.18)*(1.+w*x/(peak*peak))/(1.+x/w);
}
// stats = knee nits, peak nits, rolloff span and detail pressure.
float curve(float x,vec4 stats) {
    float knee=pq(stats.x),white=pq(203.);
    if(x<=knee)return x;
    float peak=max(white,roll(pq(stats.y),stats.z));
    float base=intensity(knee,peak);
    float y=intensity(min(roll(x,stats.z),peak),peak);
    float t=clamp((y-base)/max(1e-8,intensity(peak,peak)-base),0.,1.);
    return mix(knee,white,t/(1.+stats.w*(1.-t)));
}
float mappedLight(float n,vec4 stats) {
    return n<=stats.x?n:pqDecode(vec3(curve(pq(n),stats))).x;
}
)glsl";
    const QByteArray analyze=R"glsl(//!HOOK MAIN
//!BIND HOOKED
//!SAVE JXRC_STATS
//!WIDTH 1
//!HEIGHT 1
//!COMPUTE 1 1 128 1
)glsl"+common+R"glsl(
// One workgroup per frame. Use linear SDR bins and logarithmic HDR bins.
shared uint hist[576];
shared uint brightest;
shared vec4 stats;
shared vec4 bounds;
shared float scores[9];
float level(int i) {
    return i<64?min(203.,(float(i)+.5)*203./64.):203.*exp2((float(i)-63.5)/90.);
}
float sampleAt(vec2 pos) {
    return min(lightCap,metric(decodeLight(HOOKED_tex(pos).rgb)));
}
float predict(float n,vec4 candidate) {
    return 255.*encodeCode(mappedLight(n,candidate)/203.);
}
void hook() {
    int id=int(gl_LocalInvocationIndex);
    for(int i=id;i<576;i+=128)hist[i]=0u;
    if(id==0)brightest=0u;
    barrier();
    const float count=128.*72.;
    float top=0.;
    for(int y=0;y<72;++y) {
        vec2 pos=(vec2(id,y)+.5)/vec2(128.,72.);
        vec3 rgb=decodeLight(HOOKED_tex(pos).rgb);
        float n=min(metric(rgb),lightCap);
        int bin=n<=203.?min(63,int(n*64./203.)):min(575,64+int(log2(n/203.)*90.));
        atomicAdd(hist[bin],1u);
        top=max(top,n);
    }
    atomicMax(brightest,floatBitsToUint(top));
    barrier();
    if(id==0) {
        float hdr=count,body=0.,seen=0.;
        for(int i=0;i<64;++i) {
            float next=seen+float(hist[i]);
            body+=level(i)*max(0.,min(next,.85*count)-max(seen,.25*count));
            seen=next;
        }
        hdr-=seen;
        body+=203.*max(0.,.85*count-max(seen,.25*count));
        float ev=0.,lower=0.,p10=203.,p90=203.,peak=203.;
        float total=0.;
        for(int i=64;i<576;++i) {
            float n=level(i),freq=float(hist[i]);
            float stops=min(3.,log2(n/203.));
            ev+=freq*stops;
            lower+=clamp(.9*hdr-total,0.,freq)*stops;
            if(total<=.1*hdr)p10=n;
            if(total<.9*hdr)p90=n;
            if(hdr-total>count*.0006)peak=n;
            total+=freq;
        }
        float coverage=hdr/count;
        float fraction=fixedKnee;
#if AUTO_THRESHOLD
        fraction=clamp(.95-sqrt(coverage)*(.2+.25*ev/max(hdr,1.)),.2,.95);
#endif
        float scale=203.*exp2(-abl*smoothstep(50.,150.,body/(.6*count)));
        bounds=vec4(scale*fraction,scale*decodeCode(fraction),p10,p90);
        stats.x=CODES==1?bounds.y:bounds.x;
        stats.y=min(peak,uintBitsToFloat(brightest));
#if ROLLOFF || MPCVR
        stats.y=uintBitsToFloat(brightest);
#endif
        stats.z=max(.01,pq(p90)-pq(203.));
        stats.w=0.;
#if ROLLOFF && DETAIL
        stats.w=sqrt(coverage)*lower/max(1.,.9*hdr);
#endif
    }
    barrier();
#if ADAPTIVE
    if(id<9) {
        vec4 candidate=stats;
        candidate.x=mix(bounds.x,bounds.y,float(id)/8.);
        float target=min(32.,16.*log2(bounds.w/bounds.z));
        float span=predict(bounds.w,candidate)-predict(bounds.z,candidate);
        float cost=.1*float(id);
        float sdr=0.;
        for(int i=0;i<64;++i) {
            float n=level(i);
            sdr+=float(hist[i]);
            if(n>candidate.x)cost+=float(hist[i])/count*max(0.,255.*encodeCode(n/203.)-predict(n,candidate));
        }
        float detail=0.,edges=0.;
        for(int i=0;i<256;++i) {
            vec2 pos=(vec2(i%16,i/16)+.5)/16.;
            float a=sampleAt(pos),b=sampleAt(pos+vec2(HOOKED_pt.x,0.));
            float contrast=abs(a-b)/max(1.,max(a,b));
            if(min(a,b)>203. && contrast>.01 && contrast<.3) {
                detail+=min(1.,abs(predict(a,candidate)-predict(b,candidate))*.5);
                edges++;
            }
        }
        scores[id]=cost+min(1.,sqrt(10.*(1.-sdr/count)))*(.4*max(0.,target-span)-10.*detail/(edges+1.));
    }
    barrier();
    if(id==0) {
        int best=0;
        for(int i=1;i<9;++i)if(scores[i]<scores[best])best=i;
        stats.x=mix(bounds.x,bounds.y,float(best)/8.);
    }
#endif
    if(id==0)imageStore(out_image,ivec2(0),stats);
}
)glsl";
    return analyze+R"glsl(//!HOOK MAIN
//!BIND HOOKED
//!BIND JXRC_STATS
)glsl"+common
#ifdef JXRC_ENABLE_GPL
+R"glsl(
#if MPCVR
// MPC Video Renderer metadata spline, ported from mpcvr_tone_map.cpp.
// SPDX-License-Identifier: GPL-3.0-only
// Copyright (c) 2026 adipose and the MPC Video Renderer contributors.
vec3 spline(vec3 n,float peak) {
    float white=pq(203.),k=1.5*white-.5;
    float width=pq(max(4000.,peak))-k;
    float endPoint=white;
    if(peak<4000.) {
        float u=(pq(peak)-k)/width;
        float blend=smoothstep(0.,1.,u);
        endPoint=(white-(1.-blend)*k-width*u*(1.-u)*(1.-u))/blend;
    }
    vec3 x=pqEncode(n);
    vec3 t=clamp((x-k)/width,0.,1.);
    vec3 y=k+(endPoint-k)*smoothstep(0.,1.,t)+width*t*(1.-t)*(1.-t);
    return mix(n,pqDecode(min(y,white)),greaterThan(x,vec3(k)));
}
vec3 mpc(vec3 rgb,float peak) {
    const mat3 lms=mat3(.412109375,.166748047,.024169922,.523925781,.720458984,.075439453,.063964844,.112792969,.900390625);
    float y=dot(weights,rgb);
    if(y<=1e-6)return vec3(0.);
    float hi=maximum(rgb),lo=-maximum(-rgb);
    float level=y*pow(max(1.,hi/y),clamp(1.-pq(lo)/pq(hi),0.,1.));
    vec3 scaled=rgb*spline(vec3(level),peak).x/level;
    vec3 channels=inverse(lms)*spline(lms*rgb,peak);
    float over=max(maximum(scaled)/203.,1.);
    vec3 result=mix(scaled,max(channels,0.),1.-.7997*pow(over,-2.73));
    return result/max(203.,maximum(result));
}
#endif
)glsl"
#endif
+R"glsl(float manualLight(float n,vec4 s) {
    float light=mappedLight(n,s);
#if LOCAL_ZONES
#if LOWER_ZONES
    if(n>=s.x||s.x<=0.)return light;
    float low=0.,high=s.x;
#else
    if(n<=s.x)return n;
    float low=s.x,high=203.;
#endif
    float t=clamp((light-low)/(high-low),0.,1.);
    float stops=t<.5?mix(shadows,midtones,2.*t):mix(midtones,highlights,2.*t-1.);
    float scaled=t*exp2(stops);
    light=mix(low,high,scaled/(1.-t+scaled));
#endif
    return light;
}
vec3 mapLight(vec3 rgb,vec4 s) {
#if MPCVR
    return to709*mpc(rgb,s.y);
#elif MANUAL
#if !LOCAL_ZONES
    float y=dot(weights,rgb);
    float z=y/(203.+y);
    float shadow=shadows*(1.-smoothstep(.02,.42,z));
    float m=(z-.33)/.14;
    float ev=1.5*shadow+midtones*exp(-.5*m*m)+1.5*highlights*smoothstep(.38,.9,z);
    rgb=max(rgb*exp2(ev)+shadow*.04*203.,0.);
#endif
#if ICTCP
    // Compress both ICtCp chroma axes together until RGB fits the SDR gamut.
    const mat3 cone=mat3(1688.,683.,99.,2146.,2951.,309.,262.,462.,3688.)/4096.;
    const mat3 opponent=mat3(2048.,6610.,17933.,2048.,-13613.,-17390.,0.,7003.,-543.)/4096.;
    vec3 v=opponent*pqEncode(cone*rgb);
    if(v.x<=pq(LOWER_ZONES!=0?0.:s.x)&&maximum(rgb)<=203.)return to709*(rgb/203.);
#if LOCAL_ZONES
    float mapped=pq(manualLight(pqDecode(vec3(v.x)).x,s));
#else
    float mapped=min(pq(203.),curve(v.x,s));
#endif
    float lo=0.,hi=min(1.,mapped/max(v.x,1e-8));
    rgb=pqDecode(vec3(mapped));
    for(int step=0;step<=8;++step) {
        float scale=step==0?hi:.5*(lo+hi);
        vec3 candidate=inverse(cone)*pqDecode(inverse(opponent)*vec3(mapped,v.yz*scale));
        if(all(greaterThanEqual(candidate,vec3(0.)))&&maximum(candidate)<=203.) {
            rgb=candidate;
            if(step==0)break;
            lo=scale;
        } else hi=scale;
    }
#elif PER_CHANNEL
    rgb=vec3(manualLight(rgb.r,s),manualLight(rgb.g,s),manualLight(rgb.b,s));
#else
    float v=metric(rgb);
    if(v>(LOWER_ZONES!=0?0.:s.x))rgb=min(rgb*(manualLight(v,s)/v),203.);
#endif
    return to709*(rgb/203.);
#else
    const mat3 xyz=mat3(.636958,.2627,0.,.144617,.677998,.028073,.168881,.059302,1.060985);
    const mat3 lms=mat3(.3592,-.1922,.007,.6976,1.1004,.0749,-.0358,.0755,.8434)*xyz;
    const mat3 ictcp=mat3(.5,1.6137,4.378,.5,-3.3234,-4.2455,0.,1.7097,-.1325);
    vec3 v=ictcp*pqEncode(lms*rgb);
#if STOCK
    float reference=pow(v.x,1.18);
    float mapped=intensity(v.x,pq(max(s.y,120.)));
    float unit=80.;
#else
    if(v.x<=pq(s.x))return to709*(rgb/203.);
    float reference=v.x;
    float mapped=curve(v.x,s);
    float unit=203.;
#endif
    v.yz*=min(reference,mapped)/max(1e-8,max(reference,mapped));
    v.x=mapped;
    return to709*inverse(lms)*pqDecode(inverse(ictcp)*v)/unit;
#endif
}
vec4 hook() {
    vec3 rgb=decodeLight(HOOKED_tex(HOOKED_pos).rgb);
    vec4 stats=JXRC_STATS_tex(vec2(.5));
    vec3 result=stats.y>203.?mapLight(rgb,stats):to709*(rgb/203.);
    return vec4(encodeCode(result.r),encodeCode(result.g),encodeCode(result.b),1.);
}
)glsl";
}
}
