#include "host.h"

#include <cstdio>

extern "C" void* host_mmap_exec(unsigned long size);

namespace {
constexpr std::size_t kPoolSize = 64u * 1024u * 1024u;
std::uint8_t* g_pool = nullptr;
}

namespace host {

bool PoolInit() {
    void* const pool = host_mmap_exec(kPoolSize);
    if (pool == nullptr) {
        std::printf("host::PoolInit: mmap failed\n");
        return false;
    }
    g_pool = static_cast<std::uint8_t*>(pool);
    return true;
}

void* PoolBase() {
    return g_pool;
}

std::size_t PoolBytes() {
    return kPoolSize;
}

void CodeFlush(void* begin, std::size_t size) {
    auto* const bytes = static_cast<char*>(begin);
    __builtin___clear_cache(bytes, bytes + size);
}

}  // namespace host
