#include "jxrc/converter.hpp"
#include "jxrc/jxrc_c.h"
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

namespace {

std::vector<uint8_t> read_file_bytes(const std::filesystem::path& p) {
    std::ifstream f(p, std::ios::binary | std::ios::ate);
    assert(bool(f));
    const auto sz = f.tellg();
    std::vector<uint8_t> out(static_cast<size_t>(sz));
    f.seekg(0);
    f.read(reinterpret_cast<char*>(out.data()), sz);
    assert(bool(f));
    return out;
}

// Minimal 4x4 uncompressed 24-bit TGA -> no, let's build a valid minimal 4x4 PNG via jxrc or a minimal 2x2 BMP!
// 2x2 24bpp BMP (uncompressed, universally decoded by stb_image in regular_decode)
std::vector<uint8_t> make_test_bmp(uint32_t w, uint32_t h) {
    const uint32_t row_stride = ((w * 3 + 3) / 4) * 4;
    const uint32_t pixel_bytes = row_stride * h;
    const uint32_t file_size = 54 + pixel_bytes;
    std::vector<uint8_t> bmp(file_size, 0);
    bmp[0] = 'B'; bmp[1] = 'M';
    std::memcpy(&bmp[2], &file_size, 4);
    const uint32_t offset = 54;
    std::memcpy(&bmp[10], &offset, 4);
    const uint32_t dib_size = 40;
    std::memcpy(&bmp[14], &dib_size, 4);
    std::memcpy(&bmp[18], &w, 4);
    std::memcpy(&bmp[22], &h, 4);
    const uint16_t planes = 1, bpp = 24;
    std::memcpy(&bmp[26], &planes, 2);
    std::memcpy(&bmp[28], &bpp, 2);
    std::memcpy(&bmp[34], &pixel_bytes, 4);
    for (uint32_t y = 0; y < h; ++y) {
        for (uint32_t x = 0; x < w; ++x) {
            const size_t idx = 54 + size_t(y) * row_stride + size_t(x) * 3;
            bmp[idx + 0] = static_cast<uint8_t>((x * 37 + y * 13) & 0xFF);
            bmp[idx + 1] = static_cast<uint8_t>((x * 19 + y * 41) & 0xFF);
            bmp[idx + 2] = static_cast<uint8_t>((x * 53 + y * 7) & 0xFF);
        }
    }
    return bmp;
}

// Minimal 2-frame 2x2 animated GIF89a
std::vector<uint8_t> make_test_gif() {
    return {
        'G','I','F','8','9','a',
        2, 0, 2, 0, // 2x2
        0x80, 0, 0, // GCT flag, 2 colors
        0, 0, 0,    // color 0: black
        255, 255, 255, // color 1: white
        // Netscape 2.0 loop extension
        0x21, 0xFF, 0x0B, 'N','E','T','S','C','A','P','E','2','.','0', 3, 1, 0, 0, 0,
        // Frame 1 GCE (50ms)
        0x21, 0xF9, 4, 0, 5, 0, 0, 0,
        // Frame 1 image
        0x2C, 0, 0, 0, 0, 2, 0, 2, 0, 0,
        2, 2, 0x84, 0x51, 0,
        // Frame 2 GCE (50ms)
        0x21, 0xF9, 4, 0, 5, 0, 0, 0,
        // Frame 2 image
        0x2C, 0, 0, 0, 0, 2, 0, 2, 0, 0,
        2, 2, 0x8C, 0x51, 0,
        0x3B
    };
}

} // namespace

int main() {
    assert(jxrc_c_abi_version() == JXRC_C_ABI_VERSION);
    assert(jxrc_c_version() != nullptr && std::strlen(jxrc_c_version()) > 0);

    const auto temp_dir = std::filesystem::temp_directory_path() / "jxrc_c_api_tests";
    std::filesystem::create_directories(temp_dir);

    const auto bmp_bytes = make_test_bmp(16, 16);
    const auto bmp_path = temp_dir / "input.bmp";
    {
        std::ofstream f(bmp_path, std::ios::binary);
        f.write(reinterpret_cast<const char*>(bmp_bytes.data()), static_cast<std::streamsize>(bmp_bytes.size()));
    }

    // 1. Inspect bytes
    {
        char* info_json = nullptr;
        char* err = nullptr;
        const auto rc = jxrc_inspect_bytes(bmp_bytes.data(), bmp_bytes.size(), &info_json, &err);
        assert(rc == JXRC_OK);
        assert(err == nullptr);
        assert(info_json != nullptr);
        assert(std::string(info_json).find("\"width\":16") != std::string::npos);
        jxrc_free_string(info_json);
    }

    // 2. Preview bytes
    {
        jxrc_buffer_result_t prev{};
        const auto rc = jxrc_preview_bytes(bmp_bytes.data(), bmp_bytes.size(), 8, nullptr, &prev);
        assert(rc == JXRC_OK);
        assert(prev.error == nullptr);
        assert(prev.data != nullptr && prev.size == 8 * 8 * 4);
        assert(std::string(prev.meta_json).find("\"width\":8") != std::string::npos);
        jxrc_free_result(&prev);
    }

    // 3. Buffer-to-buffer vs File-to-file parity across targets
    struct Case { const char* ext; const char* opts; jxrc::Target target; };
    const Case cases[] = {
        {".png",  "{\"target\":\"png\",\"mode\":\"process\"}", jxrc::Target::png},
        {".jpg",  "{\"target\":\"jpeg\",\"mode\":\"process\",\"preset\":\"high\"}", jxrc::Target::jpeg},
        {".webp", "{\"target\":\"webp\",\"mode\":\"process\",\"preset\":\"high\"}", jxrc::Target::webp},
        {".jxl",  "{\"target\":\"jxl\",\"mode\":\"process\",\"preset\":\"high\"}", jxrc::Target::jxl},
        {".avif", "{\"target\":\"avif\",\"mode\":\"process\",\"preset\":\"high\"}", jxrc::Target::avif},
    };
    for (const auto& c : cases) {
        const auto out_file = temp_dir / (std::string("out") + c.ext);
        jxrc::Options cpp_opts;
        cpp_opts.mode = jxrc::Mode::process;
        cpp_opts.target = c.target;
        cpp_opts.quality.preset = jxrc::Preset::high;
        cpp_opts.overwrite = true;
        jxrc::convert(bmp_path, out_file, cpp_opts);
        const auto file_bytes = read_file_bytes(out_file);

        jxrc_buffer_result_t c_res{};
        const auto rc = jxrc_convert_bytes(bmp_bytes.data(), bmp_bytes.size(), c.opts, nullptr, &c_res);
        assert(rc == JXRC_OK);
        assert(c_res.error == nullptr);
        assert(c_res.size == file_bytes.size());
        assert(std::memcmp(c_res.data, file_bytes.data(), c_res.size) == 0);
        jxrc_free_result(&c_res);
    }

    // 4. Session reuse + animation bytes
    {
        jxrc_session_t* sess = nullptr;
        char* err = nullptr;
        assert(jxrc_session_create_bytes(bmp_bytes.data(), bmp_bytes.size(), &sess, &err) == JXRC_OK);
        assert(sess != nullptr);

        jxrc_buffer_result_t r1{}, r2{};
        assert(jxrc_session_convert_bytes(sess, "{\"target\":\"png\",\"mode\":\"process\"}", nullptr, &r1) == JXRC_OK);
        assert(r1.size > 0);
        assert(jxrc_session_convert_bytes(sess, "{\"target\":\"webp\",\"mode\":\"process\"}", nullptr, &r2) == JXRC_OK);
        assert(r2.size > 0);
        jxrc_free_result(&r1);
        jxrc_free_result(&r2);
        jxrc_session_destroy(sess);
    }

    {
        const auto gif = make_test_gif();
        jxrc_session_t* sess = nullptr;
        char* err = nullptr;
        assert(jxrc_session_create_bytes(gif.data(), gif.size(), &sess, &err) == JXRC_OK);
        jxrc_buffer_result_t anim{};
        const auto rc = jxrc_session_convert_animation_bytes(sess, "{\"target\":\"webp\"}", nullptr, &anim);
        assert(rc == JXRC_OK);
        assert(anim.size > 12 && std::memcmp(anim.data, "RIFF", 4) == 0);
        jxrc_free_result(&anim);
        jxrc_session_destroy(sess);
    }

    // 4b. Resize limits (maxEdge WxH, maxWidth/maxHeight, maxResolution, combined)
    {
        auto check_resize = [&](const char* opts_json, int exp_w, int exp_h) {
            jxrc_buffer_result_t res{};
            const auto rc = jxrc_convert_bytes(bmp_bytes.data(), bmp_bytes.size(), opts_json, nullptr, &res);
            assert(rc == JXRC_OK);
            assert(res.meta_json != nullptr);
            const std::string meta(res.meta_json);
            const std::string needle_w = "\"width\":" + std::to_string(exp_w);
            const std::string needle_h = "\"height\":" + std::to_string(exp_h);
            assert(meta.find(needle_w) != std::string::npos);
            assert(meta.find(needle_h) != std::string::npos);
            jxrc_free_result(&res);
        };
        check_resize("{\"target\":\"png\",\"mode\":\"process\",\"maxEdge\":\"2x0\"}", 2, 2);
        check_resize("{\"target\":\"png\",\"mode\":\"process\",\"maxEdge\":\"0x2\"}", 2, 2);
        check_resize("{\"target\":\"png\",\"mode\":\"process\",\"maxEdge\":\"0x0\"}", 16, 16);
        check_resize("{\"target\":\"png\",\"mode\":\"process\",\"maxResolution\":4}", 2, 2);
        check_resize("{\"target\":\"png\",\"mode\":\"process\",\"maxResolution\":\"0.000004MP\"}", 2, 2);
        check_resize("{\"target\":\"png\",\"mode\":\"process\",\"maxEdge\":\"3x4\",\"maxResolution\":4}", 2, 2);
        check_resize("{\"target\":\"png\",\"mode\":\"process\",\"maxWidth\":2,\"maxHeight\":4,\"maxResolution\":16}", 2, 2);

        for (const char* bad_json : {
            "{\"target\":\"png\",\"mode\":\"process\",\"maxEdge\":\"10x20x30\"}",
            "{\"target\":\"png\",\"mode\":\"process\",\"maxEdge\":\"-1x10\"}",
            "{\"target\":\"png\",\"mode\":\"process\",\"maxResolution\":\"abcMP\"}",
            "{\"target\":\"png\",\"mode\":\"process\",\"maxResolution\":-5}"
        }) {
            jxrc_buffer_result_t bad{};
            const auto rc = jxrc_convert_bytes(bmp_bytes.data(), bmp_bytes.size(), bad_json, nullptr, &bad);
            assert(rc == JXRC_ERR_INVALID_ARG);
            jxrc_free_result(&bad);
        }
    }

    // 4c. Geometry transforms (crop -> rotate -> flip -> resize)
    {
        auto check_geom = [&](const char* opts_json, int exp_w, int exp_h) {
            jxrc_buffer_result_t res{};
            const auto rc = jxrc_convert_bytes(bmp_bytes.data(), bmp_bytes.size(), opts_json, nullptr, &res);
            assert(rc == JXRC_OK);
            assert(res.meta_json != nullptr);
            const std::string meta(res.meta_json);
            const std::string needle_w = "\"width\":" + std::to_string(exp_w);
            const std::string needle_h = "\"height\":" + std::to_string(exp_h);
            assert(meta.find(needle_w) != std::string::npos);
            assert(meta.find(needle_h) != std::string::npos);
            jxrc_free_result(&res);
        };
        check_geom("{\"target\":\"png\",\"mode\":\"process\",\"crop\":\"8x6+2+1\"}", 8, 6);
        check_geom("{\"target\":\"png\",\"mode\":\"process\",\"crop\":{\"left\":2,\"top\":1,\"width\":8,\"height\":6},\"rotate\":90,\"flip\":\"horizontal\"}", 6, 8);
        check_geom("{\"target\":\"png\",\"mode\":\"process\",\"crop\":\"8x6+2+1\",\"rotate\":270,\"flip\":\"both\",\"maxEdge\":4}", 3, 4);

        for (const char* bad_json : {
            "{\"target\":\"png\",\"mode\":\"preserve\",\"rotate\":90}",
            "{\"target\":\"png\",\"mode\":\"process\",\"rotate\":45}",
            "{\"target\":\"png\",\"mode\":\"process\",\"flip\":\"diag\"}",
            "{\"target\":\"png\",\"mode\":\"process\",\"crop\":\"8x6\"}",
            "{\"target\":\"png\",\"mode\":\"process\",\"crop\":\"10x10+10+0\"}"
        }) {
            jxrc_buffer_result_t bad{};
            const auto rc = jxrc_convert_bytes(bmp_bytes.data(), bmp_bytes.size(), bad_json, nullptr, &bad);
            assert(rc == JXRC_ERR_INVALID_ARG);
            jxrc_free_result(&bad);
        }
    }

    // 4d. Saturation
    {
        {
            jxrc_buffer_result_t res{};
            const auto rc = jxrc_convert_bytes(bmp_bytes.data(), bmp_bytes.size(),
                "{\"target\":\"png\",\"mode\":\"process\",\"saturation\":0.5}", nullptr, &res);
            assert(rc == JXRC_OK);
            assert(res.size > 0);
            jxrc_free_result(&res);
        }
        {
            jxrc_buffer_result_t res{};
            const auto rc = jxrc_convert_bytes(bmp_bytes.data(), bmp_bytes.size(),
                "{\"target\":\"png\",\"mode\":\"process\",\"saturation\":0}", nullptr, &res);
            assert(rc == JXRC_OK);
            assert(res.size > 0);
            jxrc_free_result(&res);
        }
        for (const char* bad_json : {
            "{\"target\":\"png\",\"mode\":\"preserve\",\"saturation\":1.5}",
            "{\"target\":\"png\",\"mode\":\"process\",\"saturation\":-0.1}",
            "{\"target\":\"png\",\"mode\":\"process\",\"saturation\":5.0}"
        }) {
            jxrc_buffer_result_t bad{};
            const auto rc = jxrc_convert_bytes(bmp_bytes.data(), bmp_bytes.size(), bad_json, nullptr, &bad);
            assert(rc == JXRC_ERR_INVALID_ARG);
            jxrc_free_result(&bad);
        }
    }

    // 5. Invalid argument & pre-cancelled token
    {
        jxrc_buffer_result_t bad{};
        const auto rc = jxrc_convert_bytes(bmp_bytes.data(), bmp_bytes.size(), "{\"unknownKey\":123}", nullptr, &bad);
        assert(rc == JXRC_ERR_INVALID_ARG);
        assert(bad.error != nullptr);
        jxrc_free_result(&bad);
    }
    {
        auto* tok = jxrc_cancel_token_create();
        jxrc_cancel_token_cancel(tok);
        jxrc_buffer_result_t cancelled{};
        const auto rc = jxrc_convert_bytes(bmp_bytes.data(), bmp_bytes.size(), "{\"target\":\"png\"}", tok, &cancelled);
        assert(rc == JXRC_ERR_CANCELLED);
        jxrc_free_result(&cancelled);
        jxrc_cancel_token_destroy(tok);
    }

    std::error_code ec;
    std::filesystem::remove_all(temp_dir, ec);
    std::cout << "jxrc_c_tests passed\n";
    return 0;
}
