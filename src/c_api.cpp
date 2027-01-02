#include "jxrc/jxrc_c.h"
#include "jxrc/converter.hpp"
#include "native/image_size.h"

#include <atomic>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <limits>
#include <map>
#include <memory>
#include <new>
#include <stdexcept>
#include <string>
#include <variant>
#include <vector>

struct jxrc_cancel_token {
    std::atomic<bool> cancelled{false};
};

struct jxrc_session {
    std::unique_ptr<jxrc::ConversionSession> impl;
};

namespace {

char* dup_cstr(const std::string& s) {
    char* out = static_cast<char*>(std::malloc(s.size() + 1));
    if (!out) throw std::bad_alloc();
    std::memcpy(out, s.data(), s.size());
    out[s.size()] = '\0';
    return out;
}

uint8_t* dup_buffer(const std::vector<uint8_t>& v, size_t& out_size) {
    out_size = v.size();
    if (v.empty()) return nullptr;
    uint8_t* out = static_cast<uint8_t*>(std::malloc(v.size()));
    if (!out) throw std::bad_alloc();
    std::memcpy(out, v.data(), v.size());
    return out;
}

std::string json_escape(const std::string& s) {
    std::string out;
    out.reserve(s.size() + 8);
    out.push_back('"');
    for (unsigned char c : s) {
        switch (c) {
        case '"':  out += "\\\""; break;
        case '\\': out += "\\\\"; break;
        case '\b': out += "\\b"; break;
        case '\f': out += "\\f"; break;
        case '\n': out += "\\n"; break;
        case '\r': out += "\\r"; break;
        case '\t': out += "\\t"; break;
        default:
            if (c < 0x20) {
                char buf[7];
                std::snprintf(buf, sizeof(buf), "\\u%04x", c);
                out += buf;
            } else {
                out.push_back(static_cast<char>(c));
            }
            break;
        }
    }
    out.push_back('"');
    return out;
}

struct JsonValue;
using JsonObject = std::map<std::string, JsonValue>;
using JsonArray = std::vector<JsonValue>;

struct JsonValue {
    std::variant<std::nullptr_t, bool, double, std::string, JsonArray, JsonObject> data;

    bool is_null() const { return std::holds_alternative<std::nullptr_t>(data); }
    bool is_bool() const { return std::holds_alternative<bool>(data); }
    bool is_number() const { return std::holds_alternative<double>(data); }
    bool is_string() const { return std::holds_alternative<std::string>(data); }
    bool is_object() const { return std::holds_alternative<JsonObject>(data); }

    bool as_bool(const char* name) const {
        if (!is_bool()) throw std::invalid_argument(std::string(name) + " must be a boolean");
        return std::get<bool>(data);
    }
    double as_double(const char* name) const {
        if (!is_number()) throw std::invalid_argument(std::string(name) + " must be a number");
        double v = std::get<double>(data);
        if (!std::isfinite(v)) throw std::invalid_argument(std::string(name) + " must be finite");
        return v;
    }
    int as_int(const char* name) const {
        double v = as_double(name);
        if (std::floor(v) != v || v < std::numeric_limits<int>::min() || v > std::numeric_limits<int>::max())
            throw std::invalid_argument(std::string(name) + " must be an integer");
        return static_cast<int>(v);
    }
    unsigned as_uint(const char* name) const {
        double v = as_double(name);
        if (std::floor(v) != v || v < 0.0 || v > std::numeric_limits<unsigned>::max())
            throw std::invalid_argument(std::string(name) + " must be an unsigned integer");
        return static_cast<unsigned>(v);
    }
    const std::string& as_string(const char* name) const {
        if (!is_string()) throw std::invalid_argument(std::string(name) + " must be a string");
        return std::get<std::string>(data);
    }
    const JsonObject& as_object(const char* name) const {
        if (!is_object()) throw std::invalid_argument(std::string(name) + " must be an object");
        return std::get<JsonObject>(data);
    }
};

class JsonParser {
public:
    explicit JsonParser(const char* src) : p_(src) {}

    JsonValue parse() {
        skip_ws();
        JsonValue val = parse_value();
        skip_ws();
        if (*p_ != '\0') throw std::invalid_argument("Unexpected trailing characters in JSON");
        return val;
    }

private:
    const char* p_;

    void skip_ws() {
        while (*p_ && (*p_ == ' ' || *p_ == '\t' || *p_ == '\r' || *p_ == '\n')) ++p_;
    }

    char peek() { skip_ws(); return *p_; }

    void expect(char c) {
        skip_ws();
        if (*p_ != c) throw std::invalid_argument(std::string("Expected '") + c + "' in JSON");
        ++p_;
    }

    JsonValue parse_value() {
        char c = peek();
        if (c == '\0') throw std::invalid_argument("Unexpected end of JSON");
        if (c == 'n') return parse_null();
        if (c == 't' || c == 'f') return parse_bool();
        if (c == '"') return JsonValue{parse_string()};
        if (c == '{') return JsonValue{parse_object()};
        if (c == '[') return JsonValue{parse_array()};
        if (c == '-' || (c >= '0' && c <= '9')) return parse_number();
        throw std::invalid_argument("Invalid token in JSON");
    }

    JsonValue parse_null() {
        if (std::strncmp(p_, "null", 4) != 0) throw std::invalid_argument("Invalid literal in JSON");
        p_ += 4;
        return JsonValue{nullptr};
    }

    JsonValue parse_bool() {
        if (std::strncmp(p_, "true", 4) == 0) { p_ += 4; return JsonValue{true}; }
        if (std::strncmp(p_, "false", 5) == 0) { p_ += 5; return JsonValue{false}; }
        throw std::invalid_argument("Invalid boolean in JSON");
    }

    static void append_utf8(std::string& out, uint32_t cp) {
        if (cp <= 0x7F) {
            out.push_back(static_cast<char>(cp));
        } else if (cp <= 0x7FF) {
            out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        } else if (cp <= 0xFFFF) {
            out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
            out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        } else {
            out.push_back(static_cast<char>(0xF0 | (cp >> 18)));
            out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        }
    }

    uint32_t parse_hex4() {
        uint32_t v = 0;
        for (int i = 0; i < 4; ++i) {
            char c = *p_++;
            if (!c) throw std::invalid_argument("Unterminated unicode escape in JSON");
            v <<= 4;
            if (c >= '0' && c <= '9') v |= static_cast<uint32_t>(c - '0');
            else if (c >= 'a' && c <= 'f') v |= static_cast<uint32_t>(c - 'a' + 10);
            else if (c >= 'A' && c <= 'F') v |= static_cast<uint32_t>(c - 'A' + 10);
            else throw std::invalid_argument("Invalid unicode escape in JSON");
        }
        return v;
    }

    std::string parse_string() {
        expect('"');
        std::string out;
        while (*p_ && *p_ != '"') {
            unsigned char c = static_cast<unsigned char>(*p_++);
            if (c < 0x20) throw std::invalid_argument("Unescaped control character in JSON string");
            if (c == '\\') {
                char esc = *p_++;
                if (!esc) throw std::invalid_argument("Unterminated escape in JSON string");
                switch (esc) {
                case '"':  out.push_back('"'); break;
                case '\\': out.push_back('\\'); break;
                case '/':  out.push_back('/'); break;
                case 'b':  out.push_back('\b'); break;
                case 'f':  out.push_back('\f'); break;
                case 'n':  out.push_back('\n'); break;
                case 'r':  out.push_back('\r'); break;
                case 't':  out.push_back('\t'); break;
                case 'u': {
                    uint32_t cp = parse_hex4();
                    if (cp >= 0xD800 && cp <= 0xDBFF && p_[0] == '\\' && p_[1] == 'u') {
                        p_ += 2;
                        uint32_t low = parse_hex4();
                        if (low >= 0xDC00 && low <= 0xDFFF) {
                            cp = 0x10000 + (((cp - 0xD800) << 10) | (low - 0xDC00));
                        }
                    }
                    append_utf8(out, cp);
                    break;
                }
                default:
                    throw std::invalid_argument("Invalid escape sequence in JSON string");
                }
            } else {
                out.push_back(static_cast<char>(c));
            }
        }
        if (*p_ != '"') throw std::invalid_argument("Unterminated string in JSON");
        ++p_;
        return out;
    }

    JsonValue parse_number() {
        const char* start = p_;
        if (*p_ == '-') ++p_;
        if (*p_ == '0') {
            ++p_;
        } else if (*p_ >= '1' && *p_ <= '9') {
            while (*p_ >= '0' && *p_ <= '9') ++p_;
        } else {
            throw std::invalid_argument("Invalid number in JSON");
        }
        if (*p_ == '.') {
            ++p_;
            if (*p_ < '0' || *p_ > '9') throw std::invalid_argument("Invalid fraction in JSON number");
            while (*p_ >= '0' && *p_ <= '9') ++p_;
        }
        if (*p_ == 'e' || *p_ == 'E') {
            ++p_;
            if (*p_ == '+' || *p_ == '-') ++p_;
            if (*p_ < '0' || *p_ > '9') throw std::invalid_argument("Invalid exponent in JSON number");
            while (*p_ >= '0' && *p_ <= '9') ++p_;
        }
        char* end = nullptr;
        double val = std::strtod(start, &end);
        if (end != p_ || !std::isfinite(val)) throw std::invalid_argument("Invalid number in JSON");
        return JsonValue{val};
    }

    JsonArray parse_array() {
        expect('[');
        JsonArray arr;
        if (peek() == ']') { ++p_; return arr; }
        for (;;) {
            arr.push_back(parse_value());
            char c = peek();
            if (c == ']') { ++p_; break; }
            if (c != ',') throw std::invalid_argument("Expected ',' or ']' in JSON array");
            ++p_;
        }
        return arr;
    }

    JsonObject parse_object() {
        expect('{');
        JsonObject obj;
        if (peek() == '}') { ++p_; return obj; }
        for (;;) {
            if (peek() != '"') throw std::invalid_argument("Expected string key in JSON object");
            std::string key = parse_string();
            expect(':');
            obj.insert_or_assign(std::move(key), parse_value());
            char c = peek();
            if (c == '}') { ++p_; break; }
            if (c != ',') throw std::invalid_argument("Expected ',' or '}' in JSON object");
            ++p_;
        }
        return obj;
    }
};

jxrc::Mode parse_mode(const std::string& s) {
    if (s == "preserve") return jxrc::Mode::preserve;
    if (s == "process") return jxrc::Mode::process;
    throw std::invalid_argument("Invalid mode: " + s);
}

jxrc::Target parse_target(const std::string& s) {
    using T = jxrc::Target;
    if (s == "jpeg") return T::jpeg;
    if (s == "jpeg-gainmap") return T::jpeg_gainmap;
    if (s == "jxl") return T::jxl;
    if (s == "jxl-linear") return T::jxl_linear;
    if (s == "jxl-scrgb") return T::jxl_scrgb;
    if (s == "jxl-pq") return T::jxl_pq;
    if (s == "jxl-hlg") return T::jxl_hlg;
    if (s == "jxl-gainmap") return T::jxl_gainmap;
    if (s == "avif") return T::avif;
    if (s == "avif-pq") return T::avif_pq;
    if (s == "avif-hlg") return T::avif_hlg;
    if (s == "avif-gainmap") return T::avif_gainmap;
    if (s == "png") return T::png;
    if (s == "png-hdr" || s == "png-pq") return T::png_hdr;
    if (s == "png-hlg") return T::png_hlg;
    if (s == "webp") return T::webp;
    throw std::invalid_argument("Invalid target: " + s);
}

jxrc::Preset parse_preset(const std::string& s) {
    using P = jxrc::Preset;
    if (s == "lossless") return P::lossless;
    if (s == "high") return P::high;
    if (s == "medium") return P::medium;
    if (s == "low") return P::low;
    if (s == "custom") return P::custom;
    throw std::invalid_argument("Invalid preset: " + s);
}

jxrc::AvifChroma parse_avif_chroma(const std::string& s) {
    using C = jxrc::AvifChroma;
    if (s == "auto" || s == "automatic") return C::automatic;
    if (s == "444" || s == "yuv444") return C::yuv444;
    if (s == "420" || s == "yuv420") return C::yuv420;
    if (s == "422" || s == "yuv422") return C::yuv422;
    throw std::invalid_argument("Invalid avifChroma: " + s);
}

jxrc::ExportColorSpace parse_export_cs(const std::string& s) {
    using E = jxrc::ExportColorSpace;
    if (s == "auto" || s == "automatic") return E::automatic;
    if (s == "preserve") return E::preserve;
    if (s == "srgb") return E::srgb;
    if (s == "display-p3") return E::display_p3;
    if (s == "bt2020") return E::bt2020;
    throw std::invalid_argument("Invalid exportColorSpace: " + s);
}

jxrc::TransparencyBackground parse_transparency_bg(const std::string& s) {
    using B = jxrc::TransparencyBackground;
    if (s == "white") return B::white;
    if (s == "black") return B::black;
    if (s == "white-remove-alpha") return B::white_remove_alpha;
    if (s == "black-remove-alpha") return B::black_remove_alpha;
    throw std::invalid_argument("Invalid transparencyBackground: " + s);
}

jxrc::GainMapReconstruction parse_gainmap_recon(const std::string& s) {
    using G = jxrc::GainMapReconstruction;
    if (s == "off") return G::off;
    if (s == "auto" || s == "automatic") return G::automatic;
    if (s == "full" || s == "full-image") return G::full_image;
    throw std::invalid_argument("Invalid gainMapReconstruction: " + s);
}

jxrc::SdrToneMapper parse_tone_mapper(const std::string& s) {
    using M = jxrc::SdrToneMapper;
    if (s == "reinhard") return M::reinhard;
    if (s == "extended-reinhard") return M::extended_reinhard;
    if (s == "logarithmic") return M::logarithmic;
    if (s == "skiv") return M::skiv;
    if (s == "skiv-piecewise") return M::skiv_custom;
    if (s == "skiv-manual") return M::skiv_manual;
    if (s == "mpcvr") return M::mpcvr;
    throw std::invalid_argument("Invalid sdrToneMapper: " + s);
}

jxrc::SdrColorMapping parse_color_mapping(const std::string& s) {
    using C = jxrc::SdrColorMapping;
    if (s == "max-rgb") return C::max_rgb;
    if (s == "luminance") return C::luminance;
    if (s == "per-channel") return C::per_channel;
    if (s == "ictcp") return C::ictcp;
    throw std::invalid_argument("Invalid sdrColorMapping: " + s);
}

jxrc::RawHdrMode parse_raw_hdr_mode(const std::string& s) {
    using R = jxrc::RawHdrMode;
    if (s == "source") return R::source;
    if (s == "boost") return R::boost;
    if (s == "custom") return R::custom;
    throw std::invalid_argument("Invalid raw.hdrMode: " + s);
}

int parse_raw_wb(const JsonValue& v) {
    if (v.is_number()) return v.as_int("raw.whiteBalance");
    const auto& s = v.as_string("raw.whiteBalance");
    if (s == "camera") return 0;
    if (s == "auto") return 1;
    if (s == "daylight") return 2;
    if (s == "cloudy") return 3;
    if (s == "shade") return 4;
    if (s == "tungsten") return 5;
    if (s == "fluorescent") return 6;
    if (s == "flash") return 7;
    if (s == "kelvin") return 8;
    throw std::invalid_argument("Invalid raw.whiteBalance: " + s);
}

jxrc::GainMapChannels parse_gm_channels(const std::string& s) {
    using C = jxrc::GainMapChannels;
    if (s == "auto" || s == "automatic") return C::automatic;
    if (s == "rgb") return C::rgb;
    if (s == "mono") return C::mono;
    throw std::invalid_argument("Invalid gainMap.channels: " + s);
}

jxrc::GainMapJxlMode parse_gm_jxl_mode(const std::string& s) {
    using J = jxrc::GainMapJxlMode;
    if (s == "auto" || s == "automatic") return J::automatic;
    if (s == "modular") return J::modular;
    if (s == "xyb-vardct") return J::xyb_vardct;
    if (s == "non-xyb-vardct") return J::non_xyb_vardct;
    throw std::invalid_argument("Invalid gainMap.jxlMode: " + s);
}

void apply_quality_key(jxrc::Quality& q, const std::string& k, const JsonValue& v, bool& preset_explicit, bool& custom_triggered) {
    if (k == "preset") {
        q.preset = parse_preset(v.as_string("preset"));
        preset_explicit = true;
    } else if (k == "jxlDistance" || k == "jxl_distance") {
        q.jxl_distance = static_cast<float>(v.as_double("jxlDistance"));
        custom_triggered = true;
    } else if (k == "codecQuality" || k == "codec_quality" || k == "quality") {
        q.codec_quality = v.as_int("codecQuality");
        custom_triggered = true;
    } else if (k == "avifDepth" || k == "avif_depth") {
        q.avif_depth = v.as_int("avifDepth");
        custom_triggered = true;
    } else if (k == "pngDepth" || k == "png_depth") {
        q.png_depth = v.as_int("pngDepth");
    } else if (k == "autoBitDepth" || k == "auto_bit_depth") {
        q.auto_bit_depth = v.as_bool("autoBitDepth");
    } else if (k == "downsizeGainmap" || k == "downsize_gainmap") {
        q.downsize_gainmap = v.as_bool("downsizeGainmap");
        custom_triggered = true;
    } else if (k == "jxlEffort" || k == "jxl_effort") {
        int eff = v.as_int("jxlEffort");
        if (eff < 0 || eff > 10) throw std::invalid_argument("jxlEffort out of range");
        q.jxl_effort = static_cast<uint8_t>(eff);
        custom_triggered = true;
    } else if (k == "avifSpeed" || k == "avif_speed") {
        q.avif_speed = v.as_int("avifSpeed");
    } else if (k == "avifChroma" || k == "avif_chroma") {
        q.avif_chroma = parse_avif_chroma(v.as_string("avifChroma"));
    } else if (k == "jxlXyb" || k == "jxl_xyb") {
        q.jxl_xyb = v.as_bool("jxlXyb");
    } else if (k == "progressive") {
        q.progressive = v.as_bool("progressive");
    } else if (k == "jxlProgressiveDc" || k == "jxl_progressive_dc") {
        q.jxl_progressive_dc = v.as_bool("jxlProgressiveDc");
    } else if (k == "jxlProgressiveAc" || k == "jxl_progressive_ac") {
        q.jxl_progressive_ac = v.as_bool("jxlProgressiveAc");
    } else {
        throw std::invalid_argument("Unknown quality option: " + k);
    }
}

jxrc::Options parse_options_json(const char* options_json) {
    jxrc::Options o;
    if (!options_json || options_json[0] == '\0') return o;
    JsonValue root = JsonParser(options_json).parse();
    if (root.is_null()) return o;
    const auto& obj = root.as_object("options");

    bool preset_explicit = false;
    bool custom_triggered = false;

    for (const auto& [k, v] : obj) {
        if (v.is_null()) continue;
        if (k == "mode") {
            o.mode = parse_mode(v.as_string("mode"));
        } else if (k == "target") {
            o.target = parse_target(v.as_string("target"));
        } else if (k == "quality") {
            if (v.is_object()) {
                for (const auto& [qk, qv] : v.as_object("quality")) {
                    if (!qv.is_null()) apply_quality_key(o.quality, qk, qv, preset_explicit, custom_triggered);
                }
            } else {
                o.quality.codec_quality = v.as_int("quality");
                custom_triggered = true;
            }
        } else if (k == "preset" || k == "jxlDistance" || k == "jxl_distance" ||
                   k == "codecQuality" || k == "codec_quality" ||
                   k == "avifDepth" || k == "avif_depth" ||
                   k == "pngDepth" || k == "png_depth" ||
                   k == "autoBitDepth" || k == "auto_bit_depth" ||
                   k == "downsizeGainmap" || k == "downsize_gainmap" ||
                   k == "jxlEffort" || k == "jxl_effort" ||
                   k == "avifSpeed" || k == "avif_speed" ||
                   k == "avifChroma" || k == "avif_chroma" ||
                   k == "jxlXyb" || k == "jxl_xyb" ||
                   k == "progressive" ||
                   k == "jxlProgressiveDc" || k == "jxl_progressive_dc" ||
                   k == "jxlProgressiveAc" || k == "jxl_progressive_ac") {
            apply_quality_key(o.quality, k, v, preset_explicit, custom_triggered);
        } else if (k == "raw") {
            for (const auto& [rk, rv] : v.as_object("raw")) {
                if (rv.is_null()) continue;
                if (rk == "hdrMode" || rk == "hdr_mode") o.raw.hdr_mode = parse_raw_hdr_mode(rv.as_string("raw.hdrMode"));
                else if (rk == "exposure") o.raw.exposure = static_cast<float>(rv.as_double("raw.exposure"));
                else if (rk == "whiteBalance" || rk == "white_balance") o.raw.white_balance = parse_raw_wb(rv);
                else if (rk == "kelvin") o.raw.kelvin = rv.as_int("raw.kelvin");
                else if (rk == "highlightStops" || rk == "highlight_stops") o.raw.highlight_stops = static_cast<float>(rv.as_double("raw.highlightStops"));
                else if (rk == "shoulder") o.raw.shoulder = static_cast<float>(rv.as_double("raw.shoulder"));
                else if (rk == "targetNits" || rk == "target_nits") o.raw.target_nits = rv.as_int("raw.targetNits");
                else if (rk == "shadows") o.raw.shadows = static_cast<float>(rv.as_double("raw.shadows"));
                else if (rk == "midtones") o.raw.midtones = static_cast<float>(rv.as_double("raw.midtones"));
                else if (rk == "highlights") o.raw.highlights = static_cast<float>(rv.as_double("raw.highlights"));
                else if (rk == "cameraLook" || rk == "camera_look") o.raw.camera_look = rv.as_bool("raw.cameraLook");
                else if (rk == "linearHdr" || rk == "linear_hdr") o.raw.linear_hdr = rv.as_bool("raw.linearHdr");
                else if (rk == "autoExposure" || rk == "auto_exposure") o.raw.auto_exposure = rv.as_bool("raw.autoExposure");
                else if (rk == "autoExposureProtectHighlights" || rk == "auto_exposure_protect_highlights")
                    o.raw.auto_exposure_protect_highlights = rv.as_bool("raw.autoExposureProtectHighlights");
                else throw std::invalid_argument("Unknown raw option: " + rk);
            }
        } else if (k == "gainMap" || k == "gain_map") {
            for (const auto& [gk, gv] : v.as_object("gainMap")) {
                if (gv.is_null()) continue;
                if (gk == "scale") o.gain_map.scale = gv.as_uint("gainMap.scale");
                else if (gk == "distance") o.gain_map.distance = static_cast<float>(gv.as_double("gainMap.distance"));
                else if (gk == "quality") o.gain_map.quality = gv.as_int("gainMap.quality");
                else if (gk == "depth") o.gain_map.depth = gv.as_int("gainMap.depth");
                else if (gk == "channels") o.gain_map.channels = parse_gm_channels(gv.as_string("gainMap.channels"));
                else if (gk == "jxlMode" || gk == "jxl_mode") o.gain_map.jxl_mode = parse_gm_jxl_mode(gv.as_string("gainMap.jxlMode"));
                else throw std::invalid_argument("Unknown gainMap option: " + gk);
            }
        } else if (k == "exposure") {
            o.exposure = static_cast<float>(v.as_double("exposure"));
        } else if (k == "saturation") {
            o.saturation = static_cast<float>(v.as_double("saturation"));
        } else if (k == "crop") {
            if (v.is_string()) {
                parse_crop_spec(v.as_string("crop"), o.crop.x, o.crop.y, o.crop.width, o.crop.height);
            } else {
                const auto& co = v.as_object("crop");
                for (const auto& [ck, cv] : co) {
                    if (ck == "x" || ck == "left") o.crop.x = cv.as_uint("crop.x");
                    else if (ck == "y" || ck == "top") o.crop.y = cv.as_uint("crop.y");
                    else if (ck == "width" || ck == "w") o.crop.width = cv.as_uint("crop.width");
                    else if (ck == "height" || ck == "h") o.crop.height = cv.as_uint("crop.height");
                    else throw std::invalid_argument("Unknown crop option: " + ck);
                }
            }
        } else if (k == "rotate" || k == "rotateDegrees" || k == "rotate_degrees") {
            const int deg = v.as_int("rotate");
            if (deg != 0 && deg != 90 && deg != 180 && deg != 270)
                throw std::invalid_argument("rotate must be 0, 90, 180, or 270");
            o.rotate_degrees = static_cast<unsigned>(deg);
        } else if (k == "flip") {
            const auto& s = v.as_string("flip");
            if (s == "none") o.flip = jxrc::FlipMode::none;
            else if (s == "horizontal" || s == "h") o.flip = jxrc::FlipMode::horizontal;
            else if (s == "vertical" || s == "v") o.flip = jxrc::FlipMode::vertical;
            else if (s == "both") o.flip = jxrc::FlipMode::both;
            else throw std::invalid_argument("Unknown flip mode: " + s);
        } else if (k == "sdrToneMap" || k == "sdr_tone_map") {
            o.sdr_tone_map = v.as_bool("sdrToneMap");
        } else if (k == "sdrToneMapper" || k == "sdr_tone_mapper") {
            o.sdr_tone_mapper = parse_tone_mapper(v.as_string("sdrToneMapper"));
        } else if (k == "sdrColorMapping" || k == "sdr_color_mapping") {
            o.sdr_color_mapping = parse_color_mapping(v.as_string("sdrColorMapping"));
        } else if (k == "sdrShadows" || k == "sdr_shadows") {
            o.sdr_shadows = static_cast<float>(v.as_double("sdrShadows"));
        } else if (k == "sdrMidtones" || k == "sdr_midtones") {
            o.sdr_midtones = static_cast<float>(v.as_double("sdrMidtones"));
        } else if (k == "sdrHighlights" || k == "sdr_highlights") {
            o.sdr_highlights = static_cast<float>(v.as_double("sdrHighlights"));
        } else if (k == "sdrShoulder" || k == "sdr_shoulder") {
            o.sdr_shoulder = static_cast<float>(v.as_double("sdrShoulder"));
        } else if (k == "sdrHdrRangeNits" || k == "sdr_hdr_range_nits") {
            o.sdr_hdr_range_nits = v.as_int("sdrHdrRangeNits");
        } else if (k == "sdrAutoShoulder" || k == "sdr_auto_shoulder") {
            o.sdr_auto_shoulder = v.as_bool("sdrAutoShoulder");
        } else if (k == "sdrAutoHdrThreshold" || k == "sdr_auto_hdr_threshold") {
            o.sdr_auto_hdr_threshold = v.as_bool("sdrAutoHdrThreshold");
        } else if (k == "sdrThresholdAbl" || k == "sdr_threshold_abl") {
            o.sdr_threshold_abl_stops = v.is_bool() ? (v.as_bool("sdrThresholdAbl") ? .5f : 0.f)
                                                   : static_cast<float>(v.as_double("sdrThresholdAbl"));
        } else if (k == "sdrCodeValues" || k == "sdr_code_values") {
            if (v.as_bool("sdrCodeValues")) o.sdr_shoulder_gamma = jxrc::SdrVideoGamma::srgb;
            else o.sdr_shoulder_gamma.reset();
        } else if (k == "sdrAutoToneCurve" || k == "sdr_auto_tone_curve") {
            o.sdr_auto_tone_curve = v.as_bool("sdrAutoToneCurve");
        } else if (k == "sdrAutoHdrRange" || k == "sdr_auto_hdr_range") {
            o.sdr_auto_hdr_range = v.as_bool("sdrAutoHdrRange");
        } else if (k == "exportColorSpace" || k == "export_color_space") {
            o.export_color_space = parse_export_cs(v.as_string("exportColorSpace"));
        } else if (k == "maxEdge" || k == "max_edge") {
            if (v.is_string()) {
                parse_max_edge_spec(v.as_string("maxEdge"), o.max_edge, o.max_width, o.max_height);
            } else {
                o.max_edge = v.as_uint("maxEdge");
            }
        } else if (k == "maxWidth" || k == "max_width") {
            o.max_width = v.as_uint("maxWidth");
        } else if (k == "maxHeight" || k == "max_height") {
            o.max_height = v.as_uint("maxHeight");
        } else if (k == "maxResolution" || k == "max_resolution") {
            if (v.is_string()) {
                o.max_resolution = parse_max_resolution_spec(v.as_string("maxResolution"));
            } else {
                double d = v.as_double("maxResolution");
                if (std::floor(d) != d || d < 0.0 || d > 9007199254740991.0)
                    throw std::invalid_argument("maxResolution must be a nonnegative integer or string (e.g. \"12MP\")");
                o.max_resolution = static_cast<uint64_t>(d);
            }
        } else if (k == "postMaxEdge" || k == "post_max_edge") {
            if (v.is_string()) {
                parse_max_edge_spec(v.as_string("postMaxEdge"), o.post_max_edge, o.post_max_width, o.post_max_height);
            } else {
                o.post_max_edge = v.as_uint("postMaxEdge");
            }
        } else if (k == "postMaxWidth" || k == "post_max_width") {
            o.post_max_width = v.as_uint("postMaxWidth");
        } else if (k == "postMaxHeight" || k == "post_max_height") {
            o.post_max_height = v.as_uint("postMaxHeight");
        } else if (k == "postMaxResolution" || k == "post_max_resolution") {
            if (v.is_string()) {
                o.post_max_resolution = parse_max_resolution_spec(v.as_string("postMaxResolution"));
            } else {
                double d = v.as_double("postMaxResolution");
                if (std::floor(d) != d || d < 0.0 || d > 9007199254740991.0)
                    throw std::invalid_argument("postMaxResolution must be a nonnegative integer or string (e.g. \"12MP\")");
                o.post_max_resolution = static_cast<uint64_t>(d);
            }
        } else if (k == "threads") {
            o.threads = v.as_uint("threads");
        } else if (k == "jpegTranscoding" || k == "jpeg_transcoding") {
            o.jpeg_transcoding = v.as_bool("jpegTranscoding");
        } else if (k == "jpegTranscodingFallback" || k == "jpeg_transcoding_fallback") {
            o.jpeg_transcoding_fallback = v.as_bool("jpegTranscodingFallback");
        } else if (k == "transparencyBackground" || k == "transparency_background") {
            o.transparency_background = parse_transparency_bg(v.as_string("transparencyBackground"));
        } else if (k == "keepExif" || k == "keep_exif") {
            o.keep_exif = v.as_bool("keepExif");
        } else if (k == "overwrite") {
            o.overwrite = v.as_bool("overwrite");
        } else if (k == "srgbClamp" || k == "srgb_clamp") {
            o.srgb_clamp = v.as_bool("srgbClamp");
        } else if (k == "extendedBt2020" || k == "extended_bt2020") {
            o.extended_bt2020 = v.as_bool("extendedBt2020");
        } else if (k == "convertGamut" || k == "convert_gamut") {
            o.convert_gamut = v.as_bool("convertGamut");
        } else if (k == "gainMapReconstruction" || k == "gain_map_reconstruction") {
            o.gain_map_reconstruction = parse_gainmap_recon(v.as_string("gainMapReconstruction"));
        } else {
            throw std::invalid_argument("Unknown option: " + k);
        }
    }

    if (custom_triggered && !preset_explicit) {
        o.quality.preset = jxrc::Preset::custom;
    }
    return o;
}

const char* primaries_str(jxrc::ColorPrimaries cp) {
    switch (cp) {
    case jxrc::ColorPrimaries::bt709: return "bt709";
    case jxrc::ColorPrimaries::display_p3: return "display-p3";
    case jxrc::ColorPrimaries::bt2020: return "bt2020";
    case jxrc::ColorPrimaries::custom: return "custom";
    default: return "unspecified";
    }
}

std::string serialize_image_info(const jxrc::ImageInfo& info) {
    std::string out = "{";
    out += "\"width\":" + std::to_string(info.width);
    out += ",\"height\":" + std::to_string(info.height);
    out += ",\"bits\":" + std::to_string(info.bits);
    out += ",\"raw\":" + std::string(info.raw ? "true" : "false");
    out += ",\"gainmap\":" + std::string(info.gainmap ? "true" : "false");
    out += ",\"hdr\":" + std::string(info.hdr ? "true" : "false");
    out += ",\"wideGamut\":" + std::string(info.wide_gamut ? "true" : "false");
    out += ",\"format\":" + json_escape(info.format);
    out += ",\"transfer\":" + json_escape(info.transfer);
    out += ",\"primaries\":" + json_escape(info.primaries);
    out += ",\"animated\":" + std::string(info.animated ? "true" : "false");
    out += ",\"sourcePrimaries\":" + json_escape(primaries_str(info.source_primaries));
    out += ",\"extendedRgb\":" + std::string(info.extended_rgb ? "true" : "false");
    out += ",\"scrgb\":" + std::string(info.scrgb ? "true" : "false");
    out += "}";
    return out;
}

std::string serialize_result(const jxrc::Result& r) {
    std::string out = "{";
    out += "\"width\":" + std::to_string(r.width);
    out += ",\"height\":" + std::to_string(r.height);
    out += ",\"gainmap\":" + std::string(r.gainmap ? "true" : "false");
    out += ",\"transfer\":" + std::to_string(r.transfer);
    out += ",\"encoding\":" + json_escape(r.encoding);
    out += ",\"skipped\":" + std::string(r.skipped ? "true" : "false");
    out += ",\"colorFallback\":" + std::string(r.color_fallback ? "true" : "false");
    out += "}";
    return out;
}

std::function<bool()> make_cancel_fn(jxrc_cancel_token_t* token) {
    if (!token) return {};
    return [token]() { return token->cancelled.load(std::memory_order_relaxed); };
}

jxrc_status_t classify_exception(const std::exception& e, jxrc_cancel_token_t* cancel, char** out_error) {
    if (out_error) {
        try { *out_error = dup_cstr(e.what()); } catch (...) { *out_error = nullptr; }
    }
    if (cancel && cancel->cancelled.load(std::memory_order_relaxed)) {
        return JXRC_ERR_CANCELLED;
    }
    const std::string msg = e.what();
    if (msg.find("cancelled") != std::string::npos || msg.find("Cancelled") != std::string::npos) {
        return JXRC_ERR_CANCELLED;
    }
    if (msg.find("Cannot open") != std::string::npos || msg.find("Cannot read") != std::string::npos ||
        msg.find("Cannot publish") != std::string::npos || msg.find("Cannot create conversion staging") != std::string::npos) {
        return JXRC_ERR_IO;
    }
    return JXRC_ERR_CODEC;
}

void init_result(jxrc_buffer_result_t* out) {
    if (out) {
        out->data = nullptr;
        out->size = 0;
        out->meta_json = nullptr;
        out->error = nullptr;
    }
}

} // namespace

uint32_t jxrc_c_abi_version(void) {
    return JXRC_C_ABI_VERSION;
}

const char* jxrc_c_version(void) {
    static const std::string v = jxrc::version();
    return v.c_str();
}

jxrc_cancel_token_t* jxrc_cancel_token_create(void) {
    try {
        return new jxrc_cancel_token();
    } catch (...) {
        return nullptr;
    }
}

void jxrc_cancel_token_cancel(jxrc_cancel_token_t* token) {
    if (token) token->cancelled.store(true, std::memory_order_relaxed);
}

void jxrc_cancel_token_destroy(jxrc_cancel_token_t* token) {
    delete token;
}

jxrc_status_t jxrc_inspect_bytes(
    const uint8_t* input, size_t input_size,
    char** out_info_json, char** out_error) {
    if (out_info_json) *out_info_json = nullptr;
    if (out_error) *out_error = nullptr;
    if (!input || input_size == 0 || !out_info_json) {
        if (out_error) { try { *out_error = dup_cstr("Invalid arguments to jxrc_inspect_bytes"); } catch (...) {} }
        return JXRC_ERR_INVALID_ARG;
    }
    try {
        std::vector<uint8_t> bytes(input, input + input_size);
        const auto info = jxrc::inspect_bytes(bytes);
        *out_info_json = dup_cstr(serialize_image_info(info));
        return JXRC_OK;
    } catch (const std::invalid_argument& e) {
        if (out_error) { try { *out_error = dup_cstr(e.what()); } catch (...) {} }
        return JXRC_ERR_INVALID_ARG;
    } catch (const std::bad_alloc&) {
        return JXRC_ERR_OOM;
    } catch (const std::exception& e) {
        return classify_exception(e, nullptr, out_error);
    } catch (...) {
        return JXRC_ERR_INTERNAL;
    }
}

jxrc_status_t jxrc_preview_bytes(
    const uint8_t* input, size_t input_size, unsigned max_edge,
    jxrc_cancel_token_t* cancel, jxrc_buffer_result_t* out) {
    init_result(out);
    if (!input || input_size == 0 || !out) {
        if (out) { try { out->error = dup_cstr("Invalid arguments to jxrc_preview_bytes"); } catch (...) {} }
        return JXRC_ERR_INVALID_ARG;
    }
    try {
        std::vector<uint8_t> bytes(input, input + input_size);
        jxrc::ImageInfo source_info;
        const auto prev = jxrc::preview_bytes(bytes, max_edge ? max_edge : 384u, &source_info, make_cancel_fn(cancel));
        std::string meta = "{";
        meta += "\"width\":" + std::to_string(prev.width);
        meta += ",\"height\":" + std::to_string(prev.height);
        meta += ",\"source\":" + serialize_image_info(source_info);
        meta += "}";
        out->meta_json = dup_cstr(meta);
        out->data = dup_buffer(prev.rgba, out->size);
        return JXRC_OK;
    } catch (const std::invalid_argument& e) {
        try { out->error = dup_cstr(e.what()); } catch (...) {}
        return JXRC_ERR_INVALID_ARG;
    } catch (const std::bad_alloc&) {
        jxrc_free_result(out);
        return JXRC_ERR_OOM;
    } catch (const std::exception& e) {
        jxrc_free_result(out);
        return classify_exception(e, cancel, &out->error);
    } catch (...) {
        jxrc_free_result(out);
        return JXRC_ERR_INTERNAL;
    }
}

jxrc_status_t jxrc_convert_bytes(
    const uint8_t* input, size_t input_size,
    const char* options_json,
    jxrc_cancel_token_t* cancel,
    jxrc_buffer_result_t* out) {
    init_result(out);
    if (!input || input_size == 0 || !out) {
        if (out) { try { out->error = dup_cstr("Invalid arguments to jxrc_convert_bytes"); } catch (...) {} }
        return JXRC_ERR_INVALID_ARG;
    }
    try {
        const auto opts = parse_options_json(options_json);
        const auto res = jxrc::convert_bytes(input, input_size, opts, make_cancel_fn(cancel));
        out->meta_json = dup_cstr(serialize_result(res.result));
        out->data = dup_buffer(res.data, out->size);
        return JXRC_OK;
    } catch (const std::invalid_argument& e) {
        try { out->error = dup_cstr(e.what()); } catch (...) {}
        return JXRC_ERR_INVALID_ARG;
    } catch (const std::bad_alloc&) {
        jxrc_free_result(out);
        return JXRC_ERR_OOM;
    } catch (const std::exception& e) {
        jxrc_free_result(out);
        return classify_exception(e, cancel, &out->error);
    } catch (...) {
        jxrc_free_result(out);
        return JXRC_ERR_INTERNAL;
    }
}

jxrc_status_t jxrc_convert_file(
    const char* input_path, const char* output_path,
    const char* options_json,
    char** out_meta_json, char** out_error) {
    if (out_meta_json) *out_meta_json = nullptr;
    if (out_error) *out_error = nullptr;
    if (!input_path || !output_path) {
        if (out_error) { try { *out_error = dup_cstr("Invalid arguments to jxrc_convert_file"); } catch (...) {} }
        return JXRC_ERR_INVALID_ARG;
    }
    try {
        const auto opts = parse_options_json(options_json);
        const auto res = jxrc::convert(std::filesystem::u8path(input_path), std::filesystem::u8path(output_path), opts);
        if (out_meta_json) *out_meta_json = dup_cstr(serialize_result(res));
        return JXRC_OK;
    } catch (const std::invalid_argument& e) {
        if (out_error) { try { *out_error = dup_cstr(e.what()); } catch (...) {} }
        return JXRC_ERR_INVALID_ARG;
    } catch (const std::bad_alloc&) {
        return JXRC_ERR_OOM;
    } catch (const std::exception& e) {
        return classify_exception(e, nullptr, out_error);
    } catch (...) {
        return JXRC_ERR_INTERNAL;
    }
}

jxrc_status_t jxrc_session_create_bytes(
    const uint8_t* input, size_t input_size,
    jxrc_session_t** out_session, char** out_error) {
    if (out_session) *out_session = nullptr;
    if (out_error) *out_error = nullptr;
    if (!input || input_size == 0 || !out_session) {
        if (out_error) { try { *out_error = dup_cstr("Invalid arguments to jxrc_session_create_bytes"); } catch (...) {} }
        return JXRC_ERR_INVALID_ARG;
    }
    try {
        std::vector<uint8_t> bytes(input, input + input_size);
        auto sess = std::make_unique<jxrc_session>();
        sess->impl = std::make_unique<jxrc::ConversionSession>(std::move(bytes));
        *out_session = sess.release();
        return JXRC_OK;
    } catch (const std::invalid_argument& e) {
        if (out_error) { try { *out_error = dup_cstr(e.what()); } catch (...) {} }
        return JXRC_ERR_INVALID_ARG;
    } catch (const std::bad_alloc&) {
        return JXRC_ERR_OOM;
    } catch (const std::exception& e) {
        return classify_exception(e, nullptr, out_error);
    } catch (...) {
        return JXRC_ERR_INTERNAL;
    }
}

jxrc_status_t jxrc_session_convert_bytes(
    jxrc_session_t* session, const char* options_json,
    jxrc_cancel_token_t* cancel, jxrc_buffer_result_t* out) {
    init_result(out);
    if (!session || !session->impl || !out) {
        if (out) { try { out->error = dup_cstr("Invalid arguments to jxrc_session_convert_bytes"); } catch (...) {} }
        return JXRC_ERR_INVALID_ARG;
    }
    try {
        const auto opts = parse_options_json(options_json);
        const auto res = session->impl->convert_bytes(opts, make_cancel_fn(cancel));
        out->meta_json = dup_cstr(serialize_result(res.result));
        out->data = dup_buffer(res.data, out->size);
        return JXRC_OK;
    } catch (const std::invalid_argument& e) {
        try { out->error = dup_cstr(e.what()); } catch (...) {}
        return JXRC_ERR_INVALID_ARG;
    } catch (const std::bad_alloc&) {
        jxrc_free_result(out);
        return JXRC_ERR_OOM;
    } catch (const std::exception& e) {
        jxrc_free_result(out);
        return classify_exception(e, cancel, &out->error);
    } catch (...) {
        jxrc_free_result(out);
        return JXRC_ERR_INTERNAL;
    }
}

jxrc_status_t jxrc_session_convert_animation_bytes(
    jxrc_session_t* session, const char* options_json,
    jxrc_cancel_token_t* cancel, jxrc_buffer_result_t* out) {
    init_result(out);
    if (!session || !session->impl || !out) {
        if (out) { try { out->error = dup_cstr("Invalid arguments to jxrc_session_convert_animation_bytes"); } catch (...) {} }
        return JXRC_ERR_INVALID_ARG;
    }
    try {
        const auto opts = parse_options_json(options_json);
        const auto res = session->impl->convert_animation_bytes(opts, make_cancel_fn(cancel));
        out->meta_json = dup_cstr(serialize_result(res.result));
        out->data = dup_buffer(res.data, out->size);
        return JXRC_OK;
    } catch (const std::invalid_argument& e) {
        try { out->error = dup_cstr(e.what()); } catch (...) {}
        return JXRC_ERR_INVALID_ARG;
    } catch (const std::bad_alloc&) {
        jxrc_free_result(out);
        return JXRC_ERR_OOM;
    } catch (const std::exception& e) {
        jxrc_free_result(out);
        return classify_exception(e, cancel, &out->error);
    } catch (...) {
        jxrc_free_result(out);
        return JXRC_ERR_INTERNAL;
    }
}

void jxrc_session_destroy(jxrc_session_t* session) {
    delete session;
}

void jxrc_free_buffer(uint8_t* data) {
    std::free(data);
}

void jxrc_free_string(char* str) {
    std::free(str);
}

void jxrc_free_result(jxrc_buffer_result_t* res) {
    if (!res) return;
    std::free(res->data);
    std::free(res->meta_json);
    std::free(res->error);
    res->data = nullptr;
    res->size = 0;
    res->meta_json = nullptr;
    res->error = nullptr;
}
