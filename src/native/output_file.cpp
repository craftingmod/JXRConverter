#include "output_file.h"
#include <cstring>

namespace {
thread_local std::vector<uint8_t>* g_memory_output = nullptr;
}

std::vector<uint8_t>* active_memory_output() {
    return g_memory_output;
}

ScopedMemoryOutput::ScopedMemoryOutput(std::vector<uint8_t>& out)
    : prev_(g_memory_output) {
    g_memory_output = &out;
}

ScopedMemoryOutput::~ScopedMemoryOutput() {
    g_memory_output = prev_;
}

bool write_output_bytes(const char* path, const void* data, size_t size) {
    if (auto* mem = g_memory_output) {
        if (size > 0 && data) {
            const auto* bytes = static_cast<const uint8_t*>(data);
            mem->insert(mem->end(), bytes, bytes + size);
        }
        return true;
    }
    if (!path) return false;
    std::FILE* file = open_output_file(path);
    if (!file) return false;
    const bool wrote = size == 0 || (data && std::fwrite(data, 1, size, file) == size);
    const bool closed = std::fclose(file) == 0;
    return wrote && closed;
}
