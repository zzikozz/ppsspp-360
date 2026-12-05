#pragma once

#include <cstddef>
#include <cstdint>

// The JIT's platform layer for this harness. qemu-ppc64abi32 stands in with an mmap pool
// and clear_cache; the console backend (tests/xenon) uses xsdk_jit_pool and xsdk_code_flush.
namespace host {

bool PoolInit();
void* PoolBase();
std::size_t PoolBytes();

// Makes emitted bytes visible to instruction fetch. Under qemu the icache is coherent, so
// this only exercises the instruction sequence; on the console it is dcbst/sync/icbi/isync.
void CodeFlush(void* begin, std::size_t size);

}  // namespace host
