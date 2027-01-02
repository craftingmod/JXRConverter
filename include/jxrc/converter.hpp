#pragma once
#include "export.hpp"
#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>
#include <memory>
#include <optional>
#include <vector>

struct DecodedAnimationFrame;

namespace jxrc {
enum class Mode { preserve, process };
enum class ExportColorSpace : uint8_t { automatic, preserve, srgb, display_p3, bt2020 };
enum class ColorPrimaries : uint8_t { unspecified, bt709, display_p3, bt2020, custom };
enum class TransparencyBackground { white, black, white_remove_alpha, black_remove_alpha };
enum class GainMapReconstruction { off, automatic, full_image };
// Append targets to retain saved GUI target identifiers.
enum class Target { jpeg, jpeg_gainmap, jxl, jxl_linear, avif, avif_pq, avif_gainmap, jxl_pq, jxl_scrgb, png, png_hdr, png_hlg, jxl_hlg, avif_hlg, webp, jxl_gainmap };
enum class SdrVideoGamma : uint8_t { automatic, rec709, gamma22, gamma24, srgb };
enum class SdrColorMapping { max_rgb, luminance, per_channel, ictcp };
enum class SdrAutoToneMode { bright_highlight, preserve_details };
enum class SdrCurveMode : uint8_t { piecewise_sdr, piecewise_hdr, full_range };
enum class SdrToneMapper { reinhard, extended_reinhard, logarithmic, skiv, skiv_custom, skiv_manual, mpcvr };
enum class Preset { lossless, high, medium, low, custom };
enum class AvifChroma : uint8_t { automatic, yuv444, yuv420, yuv422 };
enum class GainMapChannels : uint8_t { automatic, rgb, mono };
enum class GainMapJxlMode : uint8_t { automatic, modular, xyb_vardct, non_xyb_vardct };
struct GainMapOptions {
    unsigned scale = 0;       // 0 = preset default; 1..128 explicit
    float distance = -1.f;    // <0 = unset; >=0 = JXL only (0..15)
    int quality = 0;          // 0 = unset; 1..100 (JPEG/AVIF direct; JXL via JxlEncoderDistanceFromQuality)
    int depth = 0;            // 0 = preset default; 8|10|12 (JPEG only allows 8)
    GainMapChannels channels = GainMapChannels::automatic;
    GainMapJxlMode jxl_mode = GainMapJxlMode::automatic;
    bool explicitly_set() const {
        return scale != 0 || distance >= 0.f || quality != 0 || depth != 0 ||
               channels != GainMapChannels::automatic || jxl_mode != GainMapJxlMode::automatic;
    }
};
struct Quality {
    Preset preset = Preset::high;
    float jxl_distance = 0.5f;
    int codec_quality = 90;
    int avif_depth = 10; // Custom maximum depth; source cap excludes full gain-map reconstruction.
    int png_depth = 16; // PNG controls are independent of preset.
    bool auto_bit_depth = true; // PNG: 8-bit sources use 8; deeper/reconstructed sources use 16.
    bool downsize_gainmap = false;
    uint8_t jxl_effort = 0; // Custom effort 1–10. Zero uses the default for the encoding mode.
    int avif_speed = 6; // AVIF encoder speed, independent of preset.
    AvifChroma avif_chroma = AvifChroma::automatic;
    bool jxl_xyb = true; // Allow equivalent sRGB and Display P3 ICC profiles to use lossy XYB.
    bool progressive = false; // Enable progressive encoding for JPEG, JXL, and layered AVIF.
    bool jxl_progressive_dc = true; // Enable PROGRESSIVE_DC for VarDCT JXL when progressive is true.
    bool jxl_progressive_ac = true; // Enable QPROGRESSIVE_AC for VarDCT JXL when progressive is true.
};
enum class RawHdrMode { source, boost, custom };
struct RawControls {
    RawHdrMode hdr_mode = RawHdrMode::source;
    float exposure = 0;
    int white_balance = 0; // camera, auto, daylight, cloudy, shade, tungsten, fluorescent, flash, kelvin
    int kelvin = 5200;
    float highlight_stops = 0;
    float shoulder = 0.5f;
    int target_nits = 1500;
    float shadows = 0, midtones = 0, highlights = 0;
    bool camera_look = true;
    bool linear_hdr = false;
    bool auto_exposure = false; // Meter scene-linear pixels before the camera look; exposure adds compensation.
    bool auto_exposure_protect_highlights = true; // Limit automatic brightening using RGB highlights.
};
enum class FlipMode : uint8_t { none, horizontal, vertical, both };
struct CropRect {
    unsigned x = 0;
    unsigned y = 0;
    unsigned width = 0;
    unsigned height = 0;
    bool active() const { return width > 0 || height > 0; }
};
struct Options {
    Mode mode = Mode::preserve;
    Target target = Target::avif;
    Quality quality;
    RawControls raw;
    float exposure = 0; // Non-RAW process-mode linear-light exposure, in stops. RAW uses raw.exposure.
    float saturation = 1; // Process-mode linear-light luminance-preserving saturation multiplier (0..4, 1 = unchanged).
    bool sdr_tone_map = false; // Map HDR highlights into SDR outputs and gain-map bases.
    SdrToneMapper sdr_tone_mapper = SdrToneMapper::skiv_custom; // SKIV with the manual SDR shoulder/range.
    SdrColorMapping sdr_color_mapping = SdrColorMapping::luminance;
    float sdr_shadows = 0, sdr_midtones = 0, sdr_highlights = 0; // SDR-only tonal adjustments, -1..1.
    float sdr_shoulder = 0.50f; // Fraction preserved below the shoulder, in linear light or output code values.
    int sdr_hdr_range_nits = 2000; // Ceiling in nits; a lower image peak maps to SDR white.
    bool sdr_auto_tone_curve = false; // SKIV piecewise highlight rolloff.
    SdrAutoToneMode sdr_auto_tone_mode = SdrAutoToneMode::preserve_details;
    bool sdr_auto_shoulder = false;
    bool sdr_auto_hdr_threshold = false;
    float sdr_threshold_abl_stops = 0; // Maximum automatic shoulder reduction in stops.
    // Independent of mode and transfer. Preserve requires a representable source gamut.
    ExportColorSpace export_color_space = ExportColorSpace::automatic;
    bool sdr_auto_hdr_range = false; // Use the prepared F32 image peak instead.
    unsigned max_edge = 0; // Square/long-edge limit (0 = unlimited).
    unsigned max_width = 0; // Max output width in display orientation (0 = unlimited).
    unsigned max_height = 0; // Max output height in display orientation (0 = unlimited).
    uint64_t max_resolution = 0; // Max output pixel count width*height (0 = unlimited).
    unsigned post_max_edge = 0; // Post-tone-map long-edge limit; keeps cached float32 render (0 = unlimited).
    unsigned post_max_width = 0; // Post-tone-map max width in display orientation (0 = unlimited).
    unsigned post_max_height = 0; // Post-tone-map max height in display orientation (0 = unlimited).
    uint64_t post_max_resolution = 0; // Post-tone-map max pixel count width*height (0 = unlimited).
    CropRect crop; // Process mode: crop in EXIF-normalized coordinates before rotate/flip/resize.
    unsigned rotate_degrees = 0; // Process mode: clockwise rotation (0, 90, 180, or 270).
    FlipMode flip = FlipMode::none; // Process mode: flip applied after crop and rotate.
    unsigned threads = 0; // Per-conversion codec budget; 0 uses automatic defaults.
    bool jpeg_transcoding = false; // Eligible SDR JPEG coefficients to JXL, without exposure/resizing.
    bool jpeg_transcoding_fallback = false; // On strict libjxl failure, normalize DCT coefficients with libjpeg-turbo and retry.
    TransparencyBackground transparency_background = TransparencyBackground::black; // Background for JPEG; remove_alpha choices flatten every format in linear light.
    bool keep_exif = false;
    bool overwrite = false;
    bool srgb_clamp = false; // Process mode: constrain output gamut to sRGB/BT.709; retain HDR transfer/headroom.
    bool extended_bt2020 = true;
    bool convert_gamut = true; // Process mode: convert scRGB to BT.2020 for wider viewer compatibility.
    std::optional<SdrVideoGamma> sdr_shoulder_gamma; // Empty selects linear light.
    // Gain-map inputs only: transfer source, repair source, or reconstruct F32.
    // Ordinary SDR/HDR sources keep their normal conversion behavior.
    GainMapReconstruction gain_map_reconstruction = GainMapReconstruction::automatic;
    GainMapOptions gain_map;
    SdrCurveMode sdr_curve_mode = SdrCurveMode::full_range;
    SdrVideoGamma image_gamma = SdrVideoGamma::automatic; // Keep direct SDR paths, otherwise render with sRGB.
};
struct Result {
    unsigned width = 0, height = 0;
    bool gainmap = false;
    int transfer = 0;
    std::string encoding;
    bool skipped = false; // Existing output with overwrite disabled; no image work performed.
    bool color_fallback = false; // Auto rendered a non-native gamut through the CMS.
};
struct BufferResult {
    Result result;
    std::vector<uint8_t> data;
};
enum class BatchOutputKind : uint8_t { frames, animated, still_frame, still_last_frame };
struct BatchOutput {
    std::filesystem::path output;
    Options options;
    BatchOutputKind kind = BatchOutputKind::frames;
    unsigned frame_index = 0; // 0-based frame index for BatchOutputKind::still_frame.
};
struct BatchResult {
    Result result;
    std::vector<std::filesystem::path> written;
};
// Throws std::invalid_argument for invalid controls, std::runtime_error for codec/I/O errors.
// Options are captured per call. Output is staged beside the destination before publication.
JXRC_API Result convert(const std::filesystem::path& input, const std::filesystem::path& output, const Options& options = {});
JXRC_API BufferResult convert_bytes(const uint8_t* input, size_t size, const Options& options = {},
                                    const std::function<bool()>& cancelled = {});
JXRC_API BufferResult convert_bytes(const std::vector<uint8_t>& input, const Options& options = {},
                                    const std::function<bool()>& cancelled = {});
struct AnimationFrame;
struct AnimationEncoding;
// A batch-scoped, thread-confined source. Compatible outputs share immutable
// float32 pixels; changed processing controls invalidate the prepared render.
class JXRC_API ConversionSession {
public:
    explicit ConversionSession(const std::filesystem::path& input);
    explicit ConversionSession(std::vector<uint8_t> input_bytes);
    ~ConversionSession();
    ConversionSession(const ConversionSession&) = delete;
    ConversionSession& operator=(const ConversionSession&) = delete;
    // Allow encoders to release working pixels early on the last output.
    // The source remains available if another conversion is requested.
    void set_render_reuse(bool enabled);
    // Read compressed bytes only. Larger files stay on disk until requested.
    // Like conversion, this must not run concurrently on the same session.
    void prefetch(size_t max_bytes, const std::function<bool()>& cancelled = {});
    Result convert(const std::filesystem::path& output, const Options& options = {});
    BufferResult convert_bytes(const Options& options = {}, const std::function<bool()>& cancelled = {});
    // Require an animated input and publish a single file with its timing and play count.
    Result convert_animation(const std::filesystem::path& output, const Options& options = {},
                             const std::function<bool()>& cancelled = {});
    BufferResult convert_animation_bytes(const Options& options = {}, const std::function<bool()>& cancelled = {});
    // Still inputs retain the requested path. Animations publish numbered stills.
    Result convert_frames(const std::filesystem::path& output, const Options& options,
                          bool rename_conflicts, const std::function<bool()>& cancelled,
                          const std::function<void(const std::filesystem::path&)>& published);
    // Process multiple outputs in a single pass per compatible decode configuration,
    // accumulating animation frames simultaneously and reusing per-frame caches.
    std::vector<BatchResult> convert_batch(const std::vector<BatchOutput>& outputs,
                                           const std::function<bool()>& cancelled = {});
private:
    friend struct AnimationImageRenderer;
    Result run(const std::filesystem::path&, const Options&, AnimationFrame*, const std::function<bool()>&,
               const AnimationEncoding* direct_frame = nullptr, ::DecodedAnimationFrame* decoded = nullptr,
               std::vector<uint8_t>* memory_output = nullptr,
               bool keep_frame_cache = false, bool keep_decoded = false);
    void load(const std::function<bool()>& cancelled);
    void read_frames(const Options&, const std::function<void(::DecodedAnimationFrame&&)>&,
                     const std::function<bool()>& cancelled);
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
struct ImageInfo {
    unsigned width = 0, height = 0, bits = 0;
    bool raw = false, gainmap = false, hdr = false, wide_gamut = false;
    std::string format, transfer, primaries;
    bool animated = false;
    ColorPrimaries source_primaries = ColorPrimaries::unspecified;
    bool extended_rgb = false; // Signed linear samples can carry out-of-gamut colors.
    bool scrgb = false; // Extended BT.709, 80 nits per unit.
};
struct Preview {
    unsigned width = 0, height = 0;
    std::vector<uint8_t> rgba; // sRGB display thumbnail, straight alpha; not an export intermediate.
};
JXRC_API ImageInfo inspect(const std::filesystem::path& input);
// Returning true cancels before opening the file or between 256 KiB reads.
JXRC_API ImageInfo inspect(const std::filesystem::path& input, const std::function<bool()>& cancelled);
JXRC_API ImageInfo inspect_bytes(const std::vector<uint8_t>& input);
// Display previews are capped at 768 px even when a larger edge is requested.
JXRC_API Preview preview(const std::filesystem::path& input, unsigned max_edge = 384);
// As above; codec calls already running finish before cancellation is checked.
JXRC_API Preview preview(const std::filesystem::path& input, unsigned max_edge, const std::function<bool()>& cancelled);
// Share already loaded bytes with metadata readers. source_info describes the
// original image, before thumbnail resizing, and is optional.
JXRC_API Preview preview_bytes(const std::vector<uint8_t>& input, unsigned max_edge = 384,
                              ImageInfo* source_info = nullptr, const std::function<bool()>& cancelled = {});
JXRC_API void validate(const Options& options);
JXRC_API std::string version();
} // namespace jxrc
