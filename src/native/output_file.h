#pragma once

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <vector>
#ifdef _WIN32
#include <filesystem>
#endif

// The converter passes UTF-8 paths to the codec writers.
inline std::FILE* open_output_file(const char* path) {
#ifdef _WIN32
    return _wfopen(std::filesystem::u8path(path).c_str(), L"wb");
#else
    return std::fopen(path, "wb");
#endif
}

std::vector<uint8_t>* active_memory_output();

class ScopedMemoryOutput {
public:
    explicit ScopedMemoryOutput(std::vector<uint8_t>& out);
    ~ScopedMemoryOutput();
    ScopedMemoryOutput(const ScopedMemoryOutput&) = delete;
    ScopedMemoryOutput& operator=(const ScopedMemoryOutput&) = delete;
private:
    std::vector<uint8_t>* prev_;
};

bool write_output_bytes(const char* path, const void* data, size_t size);
