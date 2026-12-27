#include "exif_metadata.h"
#include "codec_api.h"
#include <libheif/heif.h>
#include <algorithm>
#include <cstdint>
#include <cstring>
#include <map>
#include <memory>
#include <set>
#include <stdexcept>
#include <vector>

namespace {

constexpr size_t kReadBudget = 1024 * 1024;
constexpr size_t kCopyBudget = 48000;
constexpr size_t kMaxJpegExif = 65527;

struct TiffEntry {
    uint16_t tag = 0;
    uint16_t type = 0;
    uint32_t count = 0;
    std::vector<uint8_t> data; // Stored in little-endian byte order.
};

struct ParsedExif {
    std::map<uint16_t, TiffEntry> image;
    std::map<uint16_t, TiffEntry> photo;
    std::map<uint16_t, TiffEntry> gps;
    bool empty() const { return image.empty() && photo.empty() && gps.empty(); }
};

size_t type_width(uint16_t type) {
    static constexpr size_t kWidths[] = {0, 1, 1, 2, 4, 8, 1, 1, 2, 4, 8, 4, 8};
    return (type >= 1 && type <= 12) ? kWidths[type] : 0;
}

uint16_t read_u16(const uint8_t* p, bool le) {
    return le ? uint16_t(p[0]) | (uint16_t(p[1]) << 8)
              : (uint16_t(p[0]) << 8) | uint16_t(p[1]);
}

uint32_t read_u32(const uint8_t* p, bool le) {
    return le ? uint32_t(p[0]) | (uint32_t(p[1]) << 8) | (uint32_t(p[2]) << 16) | (uint32_t(p[3]) << 24)
              : (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) | (uint32_t(p[2]) << 8) | uint32_t(p[3]);
}

void append_u16_le(std::vector<uint8_t>& out, uint16_t v) {
    out.push_back(uint8_t(v & 0xFF));
    out.push_back(uint8_t((v >> 8) & 0xFF));
}

void append_u32_le(std::vector<uint8_t>& out, uint32_t v) {
    out.push_back(uint8_t(v & 0xFF));
    out.push_back(uint8_t((v >> 8) & 0xFF));
    out.push_back(uint8_t((v >> 16) & 0xFF));
    out.push_back(uint8_t((v >> 24) & 0xFF));
}

void write_u32_le(std::vector<uint8_t>& out, size_t at, uint32_t v) {
    out[at] = uint8_t(v & 0xFF);
    out[at + 1] = uint8_t((v >> 8) & 0xFF);
    out[at + 2] = uint8_t((v >> 16) & 0xFF);
    out[at + 3] = uint8_t((v >> 24) & 0xFF);
}

std::vector<uint8_t> to_little_endian(const uint8_t* src, size_t length, uint16_t type, bool src_le) {
    std::vector<uint8_t> out(src, src + length);
    if (src_le) return out;
    switch (type) {
    case 3: // SHORT
    case 8: // SSHORT
        for (size_t i = 0; i + 2 <= length; i += 2) std::swap(out[i], out[i + 1]);
        break;
    case 4:  // LONG
    case 5:  // RATIONAL (two 32-bit ints)
    case 9:  // SLONG
    case 10: // SRATIONAL (two 32-bit ints)
    case 11: // FLOAT
        for (size_t i = 0; i + 4 <= length; i += 4) {
            std::swap(out[i], out[i + 3]);
            std::swap(out[i + 1], out[i + 2]);
        }
        break;
    case 12: // DOUBLE
        for (size_t i = 0; i + 8 <= length; i += 8) {
            std::reverse(out.begin() + static_cast<std::ptrdiff_t>(i),
                         out.begin() + static_cast<std::ptrdiff_t>(i + 8));
        }
        break;
    default:
        break;
    }
    return out;
}

bool allowed_image_tag(uint16_t tag) {
    switch (tag) {
    case 0x010D: // DocumentName
    case 0x010E: // ImageDescription
    case 0x010F: // Make
    case 0x0110: // Model
    case 0x0131: // Software
    case 0x0132: // DateTime
    case 0x013B: // Artist
    case 0x013C: // HostComputer
    case 0x8298: // Copyright
    case 0x9C9B: // XPTitle
    case 0x9C9C: // XPComment
    case 0x9C9D: // XPAuthor
    case 0x9C9E: // XPKeywords
    case 0x9C9F: // XPSubject
        return true;
    default:
        return false;
    }
}

bool allowed_photo_tag(uint16_t tag) {
    switch (tag) {
    case 0x829A: // ExposureTime
    case 0x829D: // FNumber
    case 0x8822: // ExposureProgram
    case 0x8824: // SpectralSensitivity
    case 0x8827: // ISOSpeedRatings
    case 0x8830: // SensitivityType
    case 0x8831: // StandardOutputSensitivity
    case 0x8832: // RecommendedExposureIndex
    case 0x8833: // ISOSpeed
    case 0x8834: // ISOSpeedLatitudeyyy
    case 0x8835: // ISOSpeedLatitudezzz
    case 0x9000: // ExifVersion
    case 0x9003: // DateTimeOriginal
    case 0x9004: // DateTimeDigitized
    case 0x9010: // OffsetTime
    case 0x9011: // OffsetTimeOriginal
    case 0x9012: // OffsetTimeDigitized
    case 0x9201: // ShutterSpeedValue
    case 0x9202: // ApertureValue
    case 0x9203: // BrightnessValue
    case 0x9204: // ExposureBiasValue
    case 0x9205: // MaxApertureValue
    case 0x9206: // SubjectDistance
    case 0x9207: // MeteringMode
    case 0x9208: // LightSource
    case 0x9209: // Flash
    case 0x920A: // FocalLength
    case 0x9286: // UserComment
    case 0x9290: // SubSecTime
    case 0x9291: // SubSecTimeOriginal
    case 0x9292: // SubSecTimeDigitized
    case 0xA004: // RelatedSoundFile
    case 0xA20B: // FlashEnergy
    case 0xA215: // ExposureIndex
    case 0xA217: // SensingMethod
    case 0xA300: // FileSource
    case 0xA301: // SceneType
    case 0xA401: // CustomRendered
    case 0xA402: // ExposureMode
    case 0xA403: // WhiteBalance
    case 0xA404: // DigitalZoomRatio
    case 0xA405: // FocalLengthIn35mmFilm
    case 0xA406: // SceneCaptureType
    case 0xA407: // GainControl
    case 0xA408: // Contrast
    case 0xA409: // Saturation
    case 0xA40A: // Sharpness
    case 0xA40C: // SubjectDistanceRange
    case 0xA420: // ImageUniqueID
    case 0xA430: // CameraOwnerName
    case 0xA431: // BodySerialNumber
    case 0xA432: // LensSpecification
    case 0xA433: // LensMake
    case 0xA434: // LensModel
    case 0xA435: // LensSerialNumber
    case 0xA460: // CompositeImage
    case 0xA461: // SourceImageNumberOfCompositeImage
    case 0xA462: // SourceExposureTimesOfCompositeImage
        return true;
    default:
        return false;
    }
}

bool allowed_gps_tag(uint16_t tag) {
    return tag <= 0x001F;
}

TiffEntry make_short_entry(uint16_t tag, uint16_t value) {
    TiffEntry e{tag, 3, 1, {}};
    append_u16_le(e.data, value);
    return e;
}

TiffEntry make_long_entry(uint16_t tag, uint32_t value) {
    TiffEntry e{tag, 4, 1, {}};
    append_u32_le(e.data, value);
    return e;
}

ParsedExif parse_tiff_exif(const uint8_t* data, size_t size, bool allow_jxr_magic) {
    ParsedExif result;
    if (!data || size < 8) return result;
    bool le = false;
    if (std::memcmp(data, "II\x2a\x00", 4) == 0) {
        le = true;
    } else if (std::memcmp(data, "MM\x00\x2a", 4) == 0) {
        le = false;
    } else if (allow_jxr_magic && std::memcmp(data, "II\xbc\x01", 4) == 0) {
        le = true;
    } else {
        return result;
    }

    std::set<size_t> visited;
    size_t read_budget = kReadBudget;
    size_t copy_budget = kCopyBudget;

    auto walk = [&](auto&& self, size_t at, int kind, unsigned depth) -> void {
        if (depth > 2 || at > size - 2 || !visited.insert(at).second) return;
        const uint16_t count = read_u16(data + at, le);
        if (count > (size - at - 2) / 12) return;
        for (uint16_t i = 0; i < count; ++i) {
            const size_t entry_at = at + 2 + size_t(i) * 12;
            const uint16_t tag = read_u16(data + entry_at, le);
            const uint16_t type = read_u16(data + entry_at + 2, le);
            const uint32_t n = read_u32(data + entry_at + 4, le);
            if (kind == 0 && depth == 0 && (tag == 0x8769 || tag == 0x8825) && type == 4 && n == 1) {
                const size_t sub_at = read_u32(data + entry_at + 8, le);
                self(self, sub_at, tag == 0x8769 ? 1 : 2, depth + 1);
                continue;
            }
            const bool keep = (kind == 0 && allowed_image_tag(tag)) ||
                              (kind == 1 && allowed_photo_tag(tag)) ||
                              (kind == 2 && allowed_gps_tag(tag));
            if (!keep) continue;
            const size_t width = type_width(type);
            if (!width || !n || n > read_budget / width) continue;
            const size_t length = size_t(n) * width;
            if (length > copy_budget) continue;
            const size_t value_at = length <= 4 ? entry_at + 8 : size_t(read_u32(data + entry_at + 8, le));
            if (value_at > size || length > size - value_at) continue;

            auto& target = (kind == 0) ? result.image : (kind == 1 ? result.photo : result.gps);
            if (target.count(tag)) continue;

            TiffEntry entry{tag, type, n, to_little_endian(data + value_at, length, type, le)};
            target.emplace(tag, std::move(entry));
            read_budget -= length;
            copy_budget -= length;
        }
    };

    walk(walk, read_u32(data + 4, le), 0, 0);
    return result;
}

std::vector<uint8_t> encode_tiff_exif(ParsedExif parsed, unsigned w, unsigned h, unsigned orientation) {
    if (parsed.empty()) return {};

    parsed.image[0x0100] = make_long_entry(0x0100, w);
    parsed.image[0x0101] = make_long_entry(0x0101, h);
    parsed.image[0x0112] = make_short_entry(0x0112, uint16_t(orientation));
    parsed.photo[0xA001] = make_short_entry(0xA001, 65535); // Encoder supplies ICC/CICP.
    parsed.photo[0xA002] = make_long_entry(0xA002, w);
    parsed.photo[0xA003] = make_long_entry(0xA003, h);

    const bool has_photo = !parsed.photo.empty();
    const bool has_gps = !parsed.gps.empty();
    if (has_photo) parsed.image[0x8769] = make_long_entry(0x8769, 0);
    if (has_gps) parsed.image[0x8825] = make_long_entry(0x8825, 0);

    std::vector<uint8_t> out;
    out.reserve(512);
    // Little-endian TIFF header pointing to IFD0 at offset 8.
    out.push_back('I');
    out.push_back('I');
    append_u16_le(out, 42);
    append_u32_le(out, 8);

    auto write_ifd = [&](const std::map<uint16_t, TiffEntry>& entries,
                         std::map<uint16_t, size_t>* patch_offsets) -> size_t {
        if (out.size() & 1) out.push_back(0);
        const size_t ifd_at = out.size();
        append_u16_le(out, uint16_t(entries.size()));
        const size_t entries_start = out.size();
        out.resize(entries_start + entries.size() * 12 + 4, 0); // entries + next-IFD=0

        size_t idx = 0;
        for (const auto& [tag, entry] : entries) {
            const size_t at = entries_start + idx * 12;
            out[at] = uint8_t(tag & 0xFF);
            out[at + 1] = uint8_t((tag >> 8) & 0xFF);
            out[at + 2] = uint8_t(entry.type & 0xFF);
            out[at + 3] = uint8_t((entry.type >> 8) & 0xFF);
            write_u32_le(out, at + 4, entry.count);
            if (patch_offsets && (tag == 0x8769 || tag == 0x8825)) {
                (*patch_offsets)[tag] = at + 8;
            } else if (entry.data.size() <= 4) {
                if (!entry.data.empty()) std::memcpy(out.data() + at + 8, entry.data.data(), entry.data.size());
            } else {
                if (out.size() & 1) out.push_back(0);
                write_u32_le(out, at + 8, uint32_t(out.size()));
                out.insert(out.end(), entry.data.begin(), entry.data.end());
            }
            ++idx;
        }
        return ifd_at;
    };

    std::map<uint16_t, size_t> patches;
    write_ifd(parsed.image, &patches);
    if (has_photo) {
        const size_t photo_at = write_ifd(parsed.photo, nullptr);
        write_u32_le(out, patches.at(0x8769), uint32_t(photo_at));
    }
    if (has_gps) {
        const size_t gps_at = write_ifd(parsed.gps, nullptr);
        write_u32_le(out, patches.at(0x8825), uint32_t(gps_at));
    }

    if (out.size() > kMaxJpegExif) {
        throw std::runtime_error("Photographic EXIF exceeds JPEG metadata limit");
    }
    return out;
}

void strip_exif_prefix(const uint8_t*& data, size_t& size) {
    if (size >= 6 && std::memcmp(data, "Exif\0\0", 6) == 0) {
        data += 6;
        size -= 6;
    }
}

bool extract_jpeg_exif(const uint8_t* data, size_t size, const uint8_t*& out, size_t& out_size) {
    if (size < 4 || data[0] != 0xFF || data[1] != 0xD8) return false;
    size_t pos = 2;
    while (pos + 2 <= size) {
        if (data[pos] != 0xFF) return false;
        while (pos < size && data[pos] == 0xFF) ++pos;
        if (pos >= size) return false;
        const uint8_t marker = data[pos++];
        if (marker == 0xDA || marker == 0xD9) return false; // SOS / EOI
        if (marker == 0x01 || (marker >= 0xD0 && marker <= 0xD7)) continue;
        if (pos + 2 > size) return false;
        const size_t seg_len = (size_t(data[pos]) << 8) | size_t(data[pos + 1]);
        if (seg_len < 2 || seg_len > size - pos) return false;
        const uint8_t* payload = data + pos + 2;
        const size_t payload_len = seg_len - 2;
        if (marker == 0xE1 && payload_len >= 6 && std::memcmp(payload, "Exif\0\0", 6) == 0) {
            out = payload + 6;
            out_size = payload_len - 6;
            return true;
        }
        pos += seg_len;
    }
    return false;
}

bool extract_png_exif(const uint8_t* data, size_t size, const uint8_t*& out, size_t& out_size) {
    static constexpr uint8_t kSig[8] = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n'};
    if (size < 8 || std::memcmp(data, kSig, 8) != 0) return false;
    size_t pos = 8;
    while (pos + 12 <= size) {
        const size_t len = read_u32(data + pos, false);
        if (len > size - pos - 12) return false;
        if (std::memcmp(data + pos + 4, "eXIf", 4) == 0) {
            out = data + pos + 8;
            out_size = len;
            strip_exif_prefix(out, out_size);
            return true;
        }
        if (std::memcmp(data + pos + 4, "IEND", 4) == 0) return false;
        pos += 12 + len;
    }
    return false;
}

bool extract_webp_exif(const uint8_t* data, size_t size, const uint8_t*& out, size_t& out_size) {
    if (size < 12 || std::memcmp(data, "RIFF", 4) != 0 || std::memcmp(data + 8, "WEBP", 4) != 0) return false;
    size_t pos = 12;
    while (pos + 8 <= size) {
        const size_t len = read_u32(data + pos + 4, true);
        if (len > size - pos - 8) return false;
        if (std::memcmp(data + pos, "EXIF", 4) == 0) {
            out = data + pos + 8;
            out_size = len;
            strip_exif_prefix(out, out_size);
            return true;
        }
        pos += 8 + len + (len & 1);
    }
    return false;
}

bool extract_heif_exif(const uint8_t* data, size_t size, std::vector<uint8_t>& out) {
    if (size < 12 || std::memcmp(data + 4, "ftyp", 4) != 0) return false;
    std::unique_ptr<heif_context, decltype(&heif_context_free)> ctx(heif_context_alloc(), heif_context_free);
    if (!ctx) return false;
    if (heif_context_read_from_memory_without_copy(ctx.get(), data, size, nullptr).code != heif_error_Ok) {
        return false;
    }
    heif_image_handle* raw_handle = nullptr;
    if (heif_context_get_primary_image_handle(ctx.get(), &raw_handle).code != heif_error_Ok || !raw_handle) {
        return false;
    }
    std::unique_ptr<heif_image_handle, decltype(&heif_image_handle_release)> handle(raw_handle, heif_image_handle_release);
    heif_item_id id = 0;
    if (heif_image_handle_get_list_of_metadata_block_IDs(handle.get(), "Exif", &id, 1) != 1) return false;
    const size_t n = heif_image_handle_get_metadata_size(handle.get(), id);
    if (n < 4 || n > kReadBudget) return false;
    std::vector<uint8_t> raw(n);
    if (heif_image_handle_get_metadata(handle.get(), id, raw.data()).code != heif_error_Ok) return false;
    const size_t offset = 4 + size_t(read_u32(raw.data(), false));
    if (offset >= n) return false;
    out.assign(raw.begin() + static_cast<std::ptrdiff_t>(offset), raw.end());
    return true;
}

bool is_jxl_container(const uint8_t* data, size_t size) {
    static constexpr uint8_t kSig[12] = {0, 0, 0, 12, 'J', 'X', 'L', ' ', 0x0D, 0x0A, 0x87, 0x0A};
    return size >= 12 && std::memcmp(data, kSig, 12) == 0;
}

} // namespace

std::vector<uint8_t> portable_source_exif(const uint8_t* data, size_t size, unsigned w, unsigned h, unsigned orientation) {
    if (!data || size < 4) return {};
    try {
        if (std::memcmp(data, "II\xbc\x01", 4) == 0 ||
            std::memcmp(data, "II\x2a\x00", 4) == 0 ||
            std::memcmp(data, "MM\x00\x2a", 4) == 0) {
            return encode_tiff_exif(parse_tiff_exif(data, size, true), w, h, orientation);
        }

        const uint8_t* tiff = nullptr;
        size_t tiff_size = 0;
        if (extract_jpeg_exif(data, size, tiff, tiff_size) ||
            extract_png_exif(data, size, tiff, tiff_size) ||
            extract_webp_exif(data, size, tiff, tiff_size)) {
            return encode_tiff_exif(parse_tiff_exif(tiff, tiff_size, false), w, h, orientation);
        }

        std::vector<uint8_t> extracted;
        if (is_jxl_container(data, size)) {
            jxl_exif_orientation(data, size, &extracted);
            return encode_tiff_exif(parse_tiff_exif(extracted.data(), extracted.size(), false), w, h, orientation);
        }
        if (extract_heif_exif(data, size, extracted)) {
            return encode_tiff_exif(parse_tiff_exif(extracted.data(), extracted.size(), false), w, h, orientation);
        }
        return {};
    } catch (const std::runtime_error&) {
        throw;
    } catch (...) {
        return {};
    }
}

void prepare_export_exif(std::vector<uint8_t>& bytes, unsigned w, unsigned h) {
    if (bytes.empty()) return;
    try {
        bytes = encode_tiff_exif(parse_tiff_exif(bytes.data(), bytes.size(), false), w, h, 1);
    } catch (const std::runtime_error&) {
        throw;
    } catch (...) {
        bytes.clear();
    }
}
