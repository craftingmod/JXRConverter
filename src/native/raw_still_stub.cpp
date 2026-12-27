#include "codec_api.h"

int decode_raw(const uint8_t*, size_t, const jxrc::RawControls&, bool, unsigned,
               std::vector<uint8_t>&, unsigned&, unsigned&, int&) {
    return -1;
}

bool is_raw_tiff(const uint8_t*, size_t) {
    return false;
}

bool raw_jpeg_thumbnail(const uint8_t*, size_t, std::vector<uint8_t>&) {
    return false;
}

int decode_raw_f32(const uint8_t*, size_t, const jxrc::RawControls&, bool, unsigned,
                   std::vector<float>&, std::vector<float>&, unsigned&, unsigned&, int&) {
    return -1;
}
