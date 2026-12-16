#ifndef AZAHAR_XBOX_COMPAT_DLFCN_H
#define AZAHAR_XBOX_COMPAT_DLFCN_H

// Port stub over xsdk's missing <dlfcn.h>. xsdk/newlib has no dynamic loading.
// DynamicLibrary only uses dlopen/dlclose/dlsym/dlerror on non-Windows (Vulkan
// loader, excluded from the port census) so the stub always reports failure.
// That is explicit degradation, not silent fake success: Load() returns false
// and GetLoadError() explains why.

#ifndef RTLD_LAZY
#define RTLD_LAZY 1
#endif
#ifndef RTLD_NOW
#define RTLD_NOW 2
#endif
#ifndef RTLD_GLOBAL
#define RTLD_GLOBAL 0x100
#endif
#ifndef RTLD_LOCAL
#define RTLD_LOCAL 0
#endif

#ifdef __cplusplus
extern "C" {
#endif

inline void* dlopen(const char* /*filename*/, int /*flags*/) {
    return nullptr;
}

inline int dlclose(void* /*handle*/) {
    return -1;
}

inline void* dlsym(void* /*handle*/, const char* /*symbol*/) {
    return nullptr;
}

inline char* dlerror(void) {
    return (char*)"dynamic loading is not supported on this platform";
}

#ifdef __cplusplus
}
#endif

#endif
