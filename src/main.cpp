#include "jxrc/converter.hpp"
#include "native/image_size.h"
#include <cctype>
#include <cmath>
#include <iostream>
#include <map>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>
namespace {
void help() {
    std::cout << "jxrconvert " << jxrc::version() << R"( - LocalViewer image conversion library/CLI
Usage: jxrconvert INPUT OUTPUT [OPTIONS]
       jxrconvert INPUT [SHARED OPTIONS] -o OUTPUT1 [OPTIONS] [-o OUTPUT2 [OPTIONS] ...]
Inputs: JPEG, HEIC/HEIF, AVIF, JXL, PNG, WebP, TIFF, BMP, GIF, JPEG XR and LibRaw formats
Targets: jpeg, jpeg-gainmap, jxl, jxl-linear, jxl-scrgb, jxl-pq, jxl-gainmap, avif, avif-pq, avif-gainmap, png, png-hdr, png-hlg, jxl-hlg, avif-hlg, webp
  --target, --format TARGET     Output target (optional for .jpg/.jpeg/.jxl/.avif/.png/.apng/.webp;
                                do not pass both --target and --format in the same scope)
  --mode preserve|process       Default: preserve; auto-selects process when explicit process-only
                                options or targets are given; no automatic input-dependent fallback
  --animated                    Write one AVIF, JXL, PNG (APNG) or WebP animation
                                with source timing and loops (default: numbered stills)
                                Missing or zero delay uses 100 ms. Requires animated input.
  --still FRAME|first|last      Extract a single frame (0-based index, first, or last)
                                Conflicts with --animated in the same scope; overrides shared default after -o
  --preset lossless|high|medium|low|custom    Default: high
  --quality 1..100              Custom JPEG/AVIF/WebP quality (selects custom preset)
  --jxl-distance 0..3           Custom JXL distance (selects custom preset)
  --no-jxl-xyb                 Keep embedded ICC profiles in lossy JXL source exports
  --progressive                Enable progressive encoding for JPEG, JXL and AVIF
  --no-jxl-progressive-dc      Disable PROGRESSIVE_DC for VarDCT JXL when --progressive is set
  --no-jxl-progressive-ac      Disable QPROGRESSIVE_AC for VarDCT JXL when --progressive is set
  --jxl-effort 1..10            Custom JXL encoder effort (selects custom preset)
  --avif-depth 8|10|12          Custom AVIF maximum depth (selects custom preset)
  --avif-speed 0..10            AVIF encoder speed, slowest to fastest (default: 6)
  --avif-chroma 444|420|422     AVIF color subsampling (animated default: 444)
  --png-depth 8|16              PNG depth (independent of codec quality presets)
  --no-auto-bit-depth           Use the selected PNG depth rather than source depth
  --downsize-gainmap            Halve gain-map size (selects custom preset)
  --gain-map "k=v,..."          Gain-map options (scale=1..128, distance=0..15,
                                quality=1..100, depth=8|10|12, channels=auto|rgb|mono,
                                jxl-mode=auto|modular|xyb|non-xyb)
  --jpeg-transcoding           Lossless JPEG <-> JXL transcoding (gain maps stored at -d 0 in jhgm; requires jbrd for JXL -> JPEG)
  --jpeg-transcoding-fallback  Retry failed JPEG -> JXL transcoding via lossless DCT coefficient normalization (keeps Exif/ICC/pixels; drops non-standard tail bytes)
  --threads 0..65535            Per-conversion CPU budget; 0 = automatic
  --keep-exif                   Keep source EXIF where supported
  --transparency-background white|black|white-remove-alpha|black-remove-alpha
                               Default: black; remove-alpha flattens every output format
  --gain-map-reconstruction off|auto|full    Default: auto; Full enables HDR conversion of gain-map sources
  --overwrite                   Replace existing output after successful encoding
  -o, --output PATH             Add an output in multi-output mode (reuses cached float32 pixels;
                                animated multi-output accumulates frames in a single decode pass)
                                Options before the first -o are shared defaults; options after override that output
Processing controls (PQ/HLG targets require process mode):
  HLG uses the BT.2100 1000-nit reference display (gamma 1.2).
  --sdr-tone-map                Map HDR highlights into SDR outputs and gain-map bases
  --sdr-tone-mapper skiv-piecewise|skiv-manual|skiv|mpcvr|logarithmic|extended-reinhard|reinhard (default skiv-piecewise)
                               MPCVR measures the source peak and uses fixed 203-nit SDR white.
SDR shoulder and HDR range:
  --sdr-shoulder 0..0.99           Fraction below the shoulder (default 0.50)
  --sdr-shoulder-range 204..10000   HDR peak ceiling in nits (default 2000)
  --sdr-shoulder-auto-range        Use the F32 image peak instead of fixed nits
  --sdr-shoulder-code-values       Use sRGB codes for the shoulder and auto threshold
  --sdr-shoulder-auto-threshold    Set the SKIV shoulder from HDR area and brightness
  --sdr-shoulder-auto              Balance highlight detail and SDR brightness automatically
  --sdr-shoulder-abl [STOPS]       Lower the automatic shoulder by 0.5–4 stops (step 0.5, flag alone 0.5)
SDR tone curve:
  --sdr-piecewise-auto-tone        Adapt SKIV piecewise highlights to the HDR distribution (default off)
  --sdr-piecewise-auto-tone-mode bright-highlight|preserve-details  Default: preserve-details
  --sdr-tone-curve-mode piecewise-sdr|piecewise-hdr|full-range  SKIV manual sliders (default full-range)
  --sdr-shadows -1..1 --sdr-midtones -1..1 --sdr-highlights -1..1  Default: 0
  --sdr-color-mapping max-rgb|luminance|per-channel|ictcp  Default: luminance
Pixel processing:
  --exposure -3..3              Non-RAW linear-light exposure in stops
  --saturation 0..4             Linear-light luminance-preserving saturation (default: 1; 0 = grayscale)
  --crop WxH+X+Y                Crop in EXIF-normalized pixels (before rotate/flip/resize)
  --rotate 0|90|180|270         Rotate clockwise in degrees (after crop)
  --flip horizontal|vertical|both  Flip pixels (aliases: h|v|both; after rotate)
  --max-edge PIXELS|WxH         Limit edge(s) without upscaling or changing color (0 = unlimited)
  --max-resolution PIXELS|NMP   Limit total pixels (e.g. 2000000 or 12MP; 0 = unlimited)
  --post-max-edge PIXELS|WxH    Limit edge(s) after tone mapping, keeping cached float32 pixels (0 = unlimited)
  --post-max-resolution PX|NMP  Limit total pixels after tone mapping, keeping cached float32 pixels (0 = unlimited)
  --export-color-space auto|preserve|srgb|display-p3|bt2020
                               Auto: BT.2020 for PQ/HLG and HDR/scRGB linear JXL.
                               Display P3 for wide/HDR/scRGB SDR and gain-map outputs;
                               plain BT.709 SDR stays BT.709.
                               Preserve: require source gamut, fail on unsupported conversion.
  --srgb-clamp                 Alias for --export-color-space srgb (keeps HDR transfer/range)
  --no-convert-gamut           Keep scRGB / BT.709 primaries (conversion defaults on)
  --no-extended-bt2020          Disable extended BT.2020 working conversion for JXL
RAW controls (process mode):
  --raw-mode source|boost|custom  Source headroom, default boost, or custom controls
  --raw-auto-exposure           Meter linear RAW to 18% gray before the camera look
  --raw-ae-no-highlight-protection  Disable the auto-exposure RGB highlight guard
  --raw-exposure -3..3          Exposure in stops; compensation when auto is on
  --raw-wb camera|auto|daylight|cloudy|shade|tungsten|fluorescent|flash|kelvin
  --raw-kelvin 2000..12000      Used with --raw-wb kelvin
  --raw-highlight-stops 0..3    Highlight expansion
  --raw-shoulder 0..1           Highlight shoulder
  --raw-target-nits 1000..10000 HDR ceiling
  --raw-shadows -1..1 --raw-midtones -1..1 --raw-highlights -1..1
  --raw-no-camera-look          Disable SDR camera look
  --raw-linear-hdr              Bypass camera look in HDR
Lossless is a codec preset; JPEG remains lossy. Preserve retains source transfer,
profiles and transferable gain maps; it does not promise bit-identical RGB.
WebP is 8-bit SDR. Use process mode to convert HDR to WebP.
Plain JPEG/AVIF targets also retain existing base + gain maps in process mode
when exposure is zero and resizing is disabled.
)";
}
float number(const std::string& s) {
    size_t n=0;float v=std::stof(s,&n);if(n!=s.size()||!std::isfinite(v))throw std::invalid_argument("Invalid number: "+s);return v;
}
int integer(const std::string& s) {
    size_t n=0;int v=std::stoi(s,&n);if(n!=s.size())throw std::invalid_argument("Invalid integer: "+s);return v;
}
template<class T> T choice(const std::string& s,const std::map<std::string,T>& values) {
    auto it=values.find(s);if(it==values.end())throw std::invalid_argument("Unknown selection: "+s);return it->second;
}
void parse_gain_map(const std::string& spec, jxrc::GainMapOptions& gm) {
    if(spec.empty())throw std::invalid_argument("--gain-map cannot be empty");
    bool seen_scale=false,seen_distance=false,seen_quality=false,seen_depth=false,seen_channels=false,seen_jxl_mode=false;
    size_t start=0;
    while(start<=spec.size()) {
        const size_t comma=spec.find(',',start);
        const std::string item=comma==std::string::npos?spec.substr(start):spec.substr(start,comma-start);
        if(item.empty())throw std::invalid_argument("Empty entry in --gain-map");
        const size_t eq=item.find('=');
        if(eq==std::string::npos||eq==0||eq+1>=item.size())
            throw std::invalid_argument("Invalid --gain-map entry (expected key=value): "+item);
        const std::string key=item.substr(0,eq);
        const std::string val=item.substr(eq+1);
        auto dup=[&](bool& seen) {
            if(seen)throw std::invalid_argument("Duplicate --gain-map key: "+key);
            seen=true;
        };
        if(key=="scale") {
            dup(seen_scale);
            const int v=integer(val);
            if(v<1||v>128)throw std::invalid_argument("Gain-map scale must be between 1 and 128");
            gm.scale=static_cast<unsigned>(v);
        } else if(key=="distance") {
            dup(seen_distance);
            const float v=number(val);
            if(v<0.f||v>15.f)throw std::invalid_argument("Gain-map distance must be between 0 and 15");
            gm.distance=v;
        } else if(key=="quality") {
            dup(seen_quality);
            const int v=integer(val);
            if(v<1||v>100)throw std::invalid_argument("Gain-map quality must be between 1 and 100");
            gm.quality=v;
        } else if(key=="depth") {
            dup(seen_depth);
            const int v=integer(val);
            if(v!=8&&v!=10&&v!=12)throw std::invalid_argument("Gain-map depth must be 8, 10, or 12");
            gm.depth=v;
        } else if(key=="channels") {
            dup(seen_channels);
            gm.channels=choice<jxrc::GainMapChannels>(val,{{"auto",jxrc::GainMapChannels::automatic},{"rgb",jxrc::GainMapChannels::rgb},{"mono",jxrc::GainMapChannels::mono}});
        } else if(key=="jxl-mode") {
            dup(seen_jxl_mode);
            gm.jxl_mode=choice<jxrc::GainMapJxlMode>(val,{{"auto",jxrc::GainMapJxlMode::automatic},{"modular",jxrc::GainMapJxlMode::modular},{"xyb",jxrc::GainMapJxlMode::xyb_vardct},{"non-xyb",jxrc::GainMapJxlMode::non_xyb_vardct}});
        } else {
            throw std::invalid_argument("Unknown --gain-map key: "+key);
        }
        if(comma==std::string::npos)break;
        start=comma+1;
    }
}
std::optional<jxrc::Target> infer_target_from_path(const std::string& path) {
    std::string ext=std::filesystem::u8path(path).extension().u8string();
    for(char& ch:ext)ch=static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    if(ext==".jpg"||ext==".jpeg")return jxrc::Target::jpeg;
    if(ext==".jxl")return jxrc::Target::jxl;
    if(ext==".avif")return jxrc::Target::avif;
    if(ext==".png"||ext==".apng")return jxrc::Target::png;
    if(ext==".webp")return jxrc::Target::webp;
    return std::nullopt;
}
bool requires_process_mode(const jxrc::Options& o) {
    using E=jxrc::ExportColorSpace;
    using T=jxrc::Target;
    if(o.export_color_space==E::srgb||o.export_color_space==E::display_p3||o.export_color_space==E::bt2020)
        return true;
    if(o.image_gamma!=jxrc::SdrVideoGamma::automatic)return true;
    if(o.gain_map.explicitly_set()||o.quality.downsize_gainmap)return true;
    if(o.srgb_clamp||o.exposure!=0.f||o.saturation!=1.f||o.sdr_tone_map||!o.extended_bt2020)return true;
    if(o.crop.active()||o.rotate_degrees!=0||o.flip!=jxrc::FlipMode::none)return true;
    if(o.max_edge||o.max_width||o.max_height||o.max_resolution||
       o.post_max_edge||o.post_max_width||o.post_max_height||o.post_max_resolution)return true;
    const jxrc::RawControls d{};
    const auto& r=o.raw;
    if(r.hdr_mode!=jxrc::RawHdrMode::source||r.exposure!=0.f||r.auto_exposure||r.white_balance!=0||
       r.kelvin!=d.kelvin||r.highlight_stops!=0.f||r.shoulder!=d.shoulder||r.target_nits!=d.target_nits||
       r.shadows!=0.f||r.midtones!=0.f||r.highlights!=0.f||!r.camera_look||r.linear_hdr)return true;
    if(o.target==T::jxl_gainmap&&!o.jpeg_transcoding)return true;
    if(o.target==T::avif_pq||o.target==T::jxl_pq||o.target==T::png_hdr||
       o.target==T::avif_hlg||o.target==T::jxl_hlg||o.target==T::png_hlg)return true;
    return false;
}
struct JobState {
    std::string output;
    jxrc::Options o;
    bool target=false,custom=false,preset=false,raw_custom=false,raw_mode=false,animated=false;
    bool mode_explicit=false;
    bool target_in_scope=false,format_in_scope=false;
    std::optional<unsigned> still_frame;
    bool still_last=false;
    bool animated_in_scope=false,still_in_scope=false;
};
int run(const std::vector<std::string>& argv) {
    const auto argc=argv.size();
    if(argc==2&&argv[1]=="--help"){help();return 0;}
    if(argc==2&&argv[1]=="--version"){std::cout<<jxrc::version()<<'\n';return 0;}
    if(argc<3){help();return 2;}
    const bool multi_mode=argv[2].rfind("-",0)==0;
    JobState shared;
    std::vector<JobState> jobs;
    size_t start=multi_mode?2:3;
    if(!multi_mode){
        JobState j;j.output=argv[2];
        jobs.push_back(std::move(j));
    }
    JobState* cur=multi_mode?&shared:&jobs.back();
    for(size_t i=start;i<argc;++i) {
        const auto& arg=argv[i];
        auto value=[&]()->std::string{if(++i>=argc)throw std::invalid_argument("Missing value for "+arg);return argv[i];};
        if(arg=="-o"||arg=="--output") {
            if(!multi_mode)throw std::invalid_argument("Do not mix positional OUTPUT with -o/--output");
            JobState j=shared;
            j.animated_in_scope=false;
            j.still_in_scope=false;
            j.target_in_scope=false;
            j.format_in_scope=false;
            j.output=value();
            jobs.push_back(std::move(j));
            cur=&jobs.back();
            continue;
        }
        auto& o=cur->o;
        if(arg.rfind("--raw-",0)==0&&arg!="--raw-mode")cur->raw_custom=true;
        using T=jxrc::Target;using P=jxrc::Preset;
        if(arg=="--target"||arg=="--format") {
            if(arg=="--target") {
                if(cur->format_in_scope)throw std::invalid_argument("Cannot specify both --target and --format; use only one");
                cur->target_in_scope=true;
            } else {
                if(cur->target_in_scope)throw std::invalid_argument("Cannot specify both --target and --format; use only one");
                cur->format_in_scope=true;
            }
            o.target=choice<T>(value(),{{"jpeg",T::jpeg},{"jpeg-gainmap",T::jpeg_gainmap},{"jxl",T::jxl},{"jxl-linear",T::jxl_linear},{"jxl-scrgb",T::jxl_scrgb},{"jxl-pq",T::jxl_pq},{"jxl-gainmap",T::jxl_gainmap},{"avif",T::avif},{"avif-pq",T::avif_pq},{"avif-gainmap",T::avif_gainmap},{"png",T::png},{"png-hdr",T::png_hdr},{"png-pq",T::png_hdr},{"png-hlg",T::png_hlg},{"jxl-hlg",T::jxl_hlg},{"avif-hlg",T::avif_hlg},{"webp",T::webp}});
            cur->target=true;
        }
        else if(arg=="--mode"){o.mode=choice<jxrc::Mode>(value(),{{"preserve",jxrc::Mode::preserve},{"process",jxrc::Mode::process}});cur->mode_explicit=true;}
        else if(arg=="--preset"){o.quality.preset=choice<P>(value(),{{"lossless",P::lossless},{"high",P::high},{"medium",P::medium},{"low",P::low},{"custom",P::custom}});cur->preset=true;}
        else if(arg=="--quality"){o.quality.codec_quality=integer(value());cur->custom=true;}
        else if(arg=="--jxl-distance"){o.quality.jxl_distance=number(value());cur->custom=true;}
        else if(arg=="--no-jxl-xyb")o.quality.jxl_xyb=false;
        else if(arg=="--progressive")o.quality.progressive=true;
        else if(arg=="--no-jxl-progressive-dc")o.quality.jxl_progressive_dc=false;
        else if(arg=="--no-jxl-progressive-ac")o.quality.jxl_progressive_ac=false;
        else if(arg=="--jxl-effort") {
            const int effort=integer(value());
            if(effort<1||effort>10)throw std::invalid_argument("JXL effort must be between 1 and 10");
            o.quality.jxl_effort=static_cast<uint8_t>(effort);cur->custom=true;
        }
        else if(arg=="--avif-depth"){o.quality.avif_depth=integer(value());cur->custom=true;}
        else if(arg=="--avif-speed")o.quality.avif_speed=integer(value());
        else if(arg=="--avif-chroma") {
            using C=jxrc::AvifChroma;
            o.quality.avif_chroma=choice<C>(value(),{{"444",C::yuv444},{"420",C::yuv420},{"422",C::yuv422}});
        }
        else if(arg=="--png-depth")o.quality.png_depth=integer(value());
        else if(arg=="--no-auto-bit-depth")o.quality.auto_bit_depth=false;
        else if(arg=="--downsize-gainmap"){o.quality.downsize_gainmap=true;cur->custom=true;}
        else if(arg=="--gain-map"){parse_gain_map(value(),o.gain_map);}
        else if(arg=="--jpeg-transcoding")o.jpeg_transcoding=true;
        else if(arg=="--jpeg-transcoding-fallback")o.jpeg_transcoding_fallback=true;
        else if(arg=="--threads"){int n=integer(value());if(n<0)throw std::invalid_argument("threads must be nonnegative");o.threads=unsigned(n);}
        else if(arg=="--transparency-background")o.transparency_background=choice<jxrc::TransparencyBackground>(value(),{{"black",jxrc::TransparencyBackground::black},{"white",jxrc::TransparencyBackground::white},{"white-remove-alpha",jxrc::TransparencyBackground::white_remove_alpha},{"black-remove-alpha",jxrc::TransparencyBackground::black_remove_alpha}});
        else if(arg=="--keep-exif")o.keep_exif=true;
        else if(arg=="--gain-map-reconstruction")o.gain_map_reconstruction=choice<jxrc::GainMapReconstruction>(value(),{{"off",jxrc::GainMapReconstruction::off},{"auto",jxrc::GainMapReconstruction::automatic},{"full",jxrc::GainMapReconstruction::full_image}});
        else if(arg=="--overwrite")o.overwrite=true;
        else if(arg=="--animated") {
            if(cur->still_in_scope)throw std::invalid_argument("--animated conflicts with --still in the same scope");
            cur->animated=true;
            cur->still_frame.reset();
            cur->still_last=false;
            cur->animated_in_scope=true;
        }
        else if(arg=="--still") {
            if(cur->animated_in_scope)throw std::invalid_argument("--still conflicts with --animated in the same scope");
            const std::string spec=value();
            if(spec=="first") {
                cur->still_frame=0;
                cur->still_last=false;
            } else if(spec=="last") {
                cur->still_frame.reset();
                cur->still_last=true;
            } else {
                const int frame=integer(spec);
                if(frame<0)throw std::invalid_argument("--still frame index must be nonnegative, 'first', or 'last'");
                cur->still_frame=unsigned(frame);
                cur->still_last=false;
            }
            cur->animated=false;
            cur->still_in_scope=true;
        }
        else if(arg=="--export-color-space")o.export_color_space=choice<jxrc::ExportColorSpace>(value(),{
            {"auto",jxrc::ExportColorSpace::automatic},{"preserve",jxrc::ExportColorSpace::preserve},
            {"srgb",jxrc::ExportColorSpace::srgb},{"display-p3",jxrc::ExportColorSpace::display_p3},
            {"bt2020",jxrc::ExportColorSpace::bt2020}});
        else if(arg=="--srgb-clamp")o.srgb_clamp=true;
        else if(arg=="--sdr-tone-map")o.sdr_tone_map=true;
        else if(arg=="--sdr-tone-mapper")o.sdr_tone_mapper=choice<jxrc::SdrToneMapper>(value(),{{"skiv-manual",jxrc::SdrToneMapper::skiv_manual},{"skiv",jxrc::SdrToneMapper::skiv},{"skiv-piecewise",jxrc::SdrToneMapper::skiv_custom},{"skiv-custom",jxrc::SdrToneMapper::skiv_custom},{"mpcvr",jxrc::SdrToneMapper::mpcvr},{"logarithmic",jxrc::SdrToneMapper::logarithmic},{"reinhard",jxrc::SdrToneMapper::reinhard},{"extended-reinhard",jxrc::SdrToneMapper::extended_reinhard}});
        else if(arg=="--sdr-color-mapping")o.sdr_color_mapping=choice<jxrc::SdrColorMapping>(value(),{{"max-rgb",jxrc::SdrColorMapping::max_rgb},{"luminance",jxrc::SdrColorMapping::luminance},{"per-channel",jxrc::SdrColorMapping::per_channel},{"ictcp",jxrc::SdrColorMapping::ictcp}});
        else if(arg=="--sdr-tone-curve-mode")o.sdr_curve_mode=choice<jxrc::SdrCurveMode>(value(),{{"piecewise-sdr",jxrc::SdrCurveMode::piecewise_sdr},{"piecewise-hdr",jxrc::SdrCurveMode::piecewise_hdr},{"full-range",jxrc::SdrCurveMode::full_range}});
        else if(arg=="--sdr-shadows")o.sdr_shadows=number(value());
        else if(arg=="--sdr-midtones")o.sdr_midtones=number(value());
        else if(arg=="--sdr-highlights")o.sdr_highlights=number(value());
        else if(arg=="--sdr-shoulder")o.sdr_shoulder=number(value());
        else if(arg=="--sdr-shoulder-range")o.sdr_hdr_range_nits=integer(value());
        else if(arg=="--sdr-shoulder-code-values")o.sdr_shoulder_gamma=jxrc::SdrVideoGamma::srgb;
        else if(arg=="--sdr-shoulder-abl")
            o.sdr_threshold_abl_stops=i+1<argc && argv[i+1].rfind("--",0)!=0 && argv[i+1]!="-o"?number(value()):.5f;
        else if(arg=="--sdr-shoulder-auto")o.sdr_auto_shoulder=true;
        else if(arg=="--sdr-shoulder-auto-threshold")o.sdr_auto_hdr_threshold=true;
        else if(arg=="--sdr-piecewise-auto-tone")o.sdr_auto_tone_curve=true;
        else if(arg=="--sdr-piecewise-auto-tone-mode")o.sdr_auto_tone_mode=choice<jxrc::SdrAutoToneMode>(value(),{{"bright-highlight",jxrc::SdrAutoToneMode::bright_highlight},{"preserve-details",jxrc::SdrAutoToneMode::preserve_details}});
        else if(arg=="--sdr-shoulder-auto-range")o.sdr_auto_hdr_range=true;
        else if(arg=="--convert-gamut")o.convert_gamut=true;
        else if(arg=="--no-convert-gamut")o.convert_gamut=false;
        else if(arg=="--no-extended-bt2020")o.extended_bt2020=false;
        else if(arg=="--exposure")o.exposure=number(value());
        else if(arg=="--saturation")o.saturation=number(value());
        else if(arg=="--crop"){parse_crop_spec(value(),o.crop.x,o.crop.y,o.crop.width,o.crop.height);}
        else if(arg=="--rotate"){
            const int deg=integer(value());
            if(deg!=0&&deg!=90&&deg!=180&&deg!=270)throw std::invalid_argument("--rotate must be 0, 90, 180, or 270");
            o.rotate_degrees=static_cast<unsigned>(deg);
        }
        else if(arg=="--flip")o.flip=choice<jxrc::FlipMode>(value(),{
            {"horizontal",jxrc::FlipMode::horizontal},{"h",jxrc::FlipMode::horizontal},
            {"vertical",jxrc::FlipMode::vertical},{"v",jxrc::FlipMode::vertical},
            {"both",jxrc::FlipMode::both}});
        else if(arg=="--max-edge"){parse_max_edge_spec(value(),o.max_edge,o.max_width,o.max_height);}
        else if(arg=="--max-resolution"){o.max_resolution=parse_max_resolution_spec(value());}
        else if(arg=="--post-max-edge"){parse_max_edge_spec(value(),o.post_max_edge,o.post_max_width,o.post_max_height);}
        else if(arg=="--post-max-resolution"){o.post_max_resolution=parse_max_resolution_spec(value());}
        else if(arg=="--raw-mode"){o.raw.hdr_mode=choice<jxrc::RawHdrMode>(value(),{{"source",jxrc::RawHdrMode::source},{"boost",jxrc::RawHdrMode::boost},{"custom",jxrc::RawHdrMode::custom}});cur->raw_mode=true;}
        else if(arg=="--raw-auto-exposure")o.raw.auto_exposure=true;
        else if(arg=="--raw-ae-no-highlight-protection")o.raw.auto_exposure_protect_highlights=false;
        else if(arg=="--raw-exposure")o.raw.exposure=number(value());
        else if(arg=="--raw-wb")o.raw.white_balance=choice<int>(value(),{{"camera",0},{"auto",1},{"daylight",2},{"cloudy",3},{"shade",4},{"tungsten",5},{"fluorescent",6},{"flash",7},{"kelvin",8}});
        else if(arg=="--raw-kelvin")o.raw.kelvin=integer(value());
        else if(arg=="--raw-highlight-stops")o.raw.highlight_stops=number(value());
        else if(arg=="--raw-shoulder")o.raw.shoulder=number(value());
        else if(arg=="--raw-target-nits")o.raw.target_nits=integer(value());
        else if(arg=="--raw-shadows")o.raw.shadows=number(value());
        else if(arg=="--raw-midtones")o.raw.midtones=number(value());
        else if(arg=="--raw-highlights")o.raw.highlights=number(value());
        else if(arg=="--raw-no-camera-look")o.raw.camera_look=false;
        else if(arg=="--raw-linear-hdr")o.raw.linear_hdr=true;
        else throw std::invalid_argument("Unknown option: "+arg);
    }
    if(jobs.empty())throw std::invalid_argument("At least one output is required (OUTPUT or -o/--output)");
    for(auto& job:jobs) {
        if(job.output.empty())throw std::invalid_argument("Output path cannot be empty");
        if(job.raw_custom&&!job.raw_mode)job.o.raw.hdr_mode=jxrc::RawHdrMode::custom;
        if(!job.target) {
            const auto inferred=infer_target_from_path(job.output);
            if(!inferred)throw std::invalid_argument("Cannot infer target from extension for "+job.output+"; specify --target or --format");
            job.o.target=*inferred;
            job.target=true;
        }
        if(job.custom) {
            if(job.preset&&job.o.quality.preset!=jxrc::Preset::custom)
                throw std::invalid_argument("Custom quality flags conflict with the selected preset for "+job.output);
            job.o.quality.preset=jxrc::Preset::custom;
        }
        if(!job.mode_explicit&&requires_process_mode(job.o))
            job.o.mode=jxrc::Mode::process;
        jxrc::validate(job.o);
    }
    std::vector<jxrc::BatchOutput> batch;
    batch.reserve(jobs.size());
    for(const auto& job:jobs) {
        jxrc::BatchOutput item;
        item.output=std::filesystem::u8path(job.output);
        item.options=job.o;
        if(job.animated)item.kind=jxrc::BatchOutputKind::animated;
        else if(job.still_last)item.kind=jxrc::BatchOutputKind::still_last_frame;
        else if(job.still_frame){item.kind=jxrc::BatchOutputKind::still_frame;item.frame_index=*job.still_frame;}
        else item.kind=jxrc::BatchOutputKind::frames;
        batch.push_back(std::move(item));
    }
    jxrc::ConversionSession session(std::filesystem::u8path(argv[1]));
    const auto results=session.convert_batch(batch);
    for(size_t idx=0;idx<jobs.size();++idx) {
        const auto& job=jobs[idx];
        const auto& batch_result=results[idx];
        if(batch_result.result.skipped){std::cout<<"Skipped existing output: "<<job.output<<'\n';continue;}
        if(batch_result.result.color_fallback)std::cerr<<"Warning: rendered custom source colors in a supported output gamut. Use --export-color-space preserve to require the original gamut.\n";
        for(const auto& path:batch_result.written)
            std::cout<<batch_result.result.width<<'x'<<batch_result.result.height<<" "<<batch_result.result.encoding<<" -> "<<path.u8string()<<'\n';
    }
    return 0;
}
}
#ifdef _WIN32
int wmain(int argc,wchar_t** argv) try {
    std::vector<std::string> args;
    args.reserve(argc);
    for(int i=0;i<argc;++i)args.push_back(std::filesystem::path(argv[i]).u8string());
    return run(args);
}
#else
int main(int argc,char** argv) try {
    return run(std::vector<std::string>(argv,argv+argc));
}
#endif
catch(const std::invalid_argument& e){std::cerr<<"Invalid arguments: "<<e.what()<<'\n';return 2;}
catch(const std::out_of_range& e){std::cerr<<"Invalid numeric argument: "<<e.what()<<'\n';return 2;}
catch(const std::exception& e){std::cerr<<"Conversion failed: "<<e.what()<<'\n';return 1;}
