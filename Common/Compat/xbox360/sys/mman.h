#ifndef AZAHAR_XBOX_COMPAT_SYS_MMAN_H
#define AZAHAR_XBOX_COMPAT_SYS_MMAN_H

// Port shim over xsdk/newlib's <sys/mman.h>. newlib has mmap/munmap but no
// POSIX shared-memory (shm_open/shm_unlink); declare them so MemArenaPosix.cpp
// compiles. The compat stubs return -1, so MemArena falls back to tmpfs.
#include_next <sys/mman.h>

#ifndef SHM_NAME_MAX
#define SHM_NAME_MAX 64
#endif

#ifdef __cplusplus
extern "C" {
#endif

int shm_open(const char *name, int oflag, mode_t mode);
int shm_unlink(const char *name);

#ifdef __cplusplus
}
#endif

#endif