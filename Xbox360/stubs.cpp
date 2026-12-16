#include "ppsspp_config.h"

#if PPSSPP_PLATFORM(XBOX360)

#include <string>
#include <string_view>
#include <vector>
#include <cerrno>
#include <pthread.h>
#include <sys/types.h>
#include <time.h>
#include <xsdk/net.h>

#include "Common/System/System.h"
#include "Common/VR/PPSSPPVR.h"

#include "glslang/OSDependent/osinclude.h"

class Vulkan4XenonDrawContext;

// XNetStartup limits: libxsdk's weak default is all-zero (no sockets), which makes
// every socket() fail with EACCES. Match XAM's own defaults.
extern "C" const XsdkNetworkLimits xsdk_network_limits = { 32, 8, 16, 16 };

// newlib/xsdk has no usleep; build it on xsdk's nanosleep. (The previous
// no-op stub made every sleep_ms in the tree return instantly.)
extern "C" int usleep(useconds_t usec) {
	struct timespec req;
	req.tv_sec = (time_t)(usec / 1000000);
	req.tv_nsec = (long)((usec % 1000000) * 1000);
	return nanosleep(&req, nullptr);
}

// libc gaps.
extern "C" int flock(int fd, int operation) { (void)fd; (void)operation; return 0; }
extern "C" int pthread_setname_np(pthread_t name, const char *n) { (void)name; (void)n; return 0; }
extern "C" int execve(const char *path, char *const argv[], char *const envp[]) { (void)path; (void)argv; (void)envp; errno = 1; return -1; }
extern "C" int fork() { errno = 1; return -1; }
extern "C" int wait(int *status) { (void)status; errno = 1; return -1; }
extern "C" int execvp(const char *file, char *const argv[]) { (void)file; (void)argv; errno = 1; return -1; }
extern "C" pid_t waitpid(pid_t pid, int *status, int options) { (void)pid; (void)status; (void)options; errno = 1; return -1; }
extern "C" int gethostname(char *name, size_t len) {
	if (!name || len == 0) { errno = 1; return -1; }
	const char *host = "xbox360";
	size_t i = 0;
	for (; i + 1 < len && host[i]; i++) {
		name[i] = host[i];
	}
	name[i] = '\0';
	return 0;
}

// VR is disabled on Xbox 360.
bool IsVREnabled() { return false; }
bool IsBigScreenVRMode() { return false; }
int GetVRPassesCount() { return 1; }
bool IsFlatVRGame() { return false; }
bool IsGameVRScene() { return false; }
bool IsImmersiveVRMode() { return false; }
bool IsFlatVRScene() { return false; }
bool Is2DVRObject(float *projMatrix, bool ortho) { (void)projMatrix; (void)ortho; return false; }
void UpdateVRParams(float *projMatrix) { (void)projMatrix; }
void UpdateVRProjection(float *projMatrix, float *output) { (void)projMatrix; (void)output; }
void UpdateVRView(float *leftEye, float *rightEye) { (void)leftEye; (void)rightEye; }
void SetVRCompat(VRCompatFlag flag, long value) { (void)flag; (void)value; }
// The remaining VR/Adreno entry points the UI needs are stubbed in main.cpp
// (next to the other frontend System_* functions), not here.

// The UI frontend (PPSSPPXbox360, PPSSPP_XBOX360_UI) gets the real versions
// from UI/NativeApp.cpp; these stubs are only for targets that link this file
// without the UI (PPSSPPUnitTest).
#ifndef PPSSPP_XBOX360_UI
void System_PostUIMessage(UIMessage message, std::string_view param) {
	(void)message;
	(void)param;
}

// Save secrets are not implemented.
bool NativeSaveSecret(std::string_view nameOfSecret, std::string_view data) {
	(void)nameOfSecret;
	(void)data;
	return false;
}
#endif

// OSDependent (glslang) is not built; provide a single-slot TLS and no-op locks.
namespace glslang {
static void *tlsSlot = nullptr;
void InitGlobalLock() {}
void GetGlobalLock() {}
void ReleaseGlobalLock() {}
OS_TLSIndex OS_AllocTLSIndex() { return &tlsSlot; }
bool OS_SetTLSValue(OS_TLSIndex, void *value) { tlsSlot = value; return true; }
void *OS_GetTLSValue(OS_TLSIndex) { return tlsSlot; }
bool OS_FreeTLSIndex(OS_TLSIndex) { return true; }
void OS_DumpMemoryCounters() {}
}

// The real Draw::T3DCreateVulkan4XenonContext is provided by
// Common/GPU/Vulkan4Xenon/thin3d_v4x.cpp; no stub needed.

// aemu_postoffice native transport is not built; stub the entry points.

// aemu_postoffice native transport is not built; stub the entry points.
extern "C" {
int native_connect_tcp_sock(const void *, const void *, const void *, const void *, bool (*)(void *), void *) { return -1; }
int native_close_tcp_sock(int) { return -1; }
int native_send(int, const char *, int) { return -1; }
int native_recv(int, char *, int) { return -1; }
int native_peek(int, char *, int) { return -1; }
bool native_send_buf_not_full(int) { return false; }
void native_wait(int, bool, int) {}
int native_hung_up(int) { return 0; }
}

namespace aemu_postoffice_server {
int native_close(int) { return 0; }
int native_wait_multiple(const std::vector<int> &, const std::vector<int> &, int) { return 0; }
int native_tcp_listen(std::string, unsigned short) { return -1; }
int get_addr_family(std::string) { return 0; }
int native_get_last_socket_error() { return 0; }
int native_accept(int, std::string *, unsigned short *) { return -1; }
bool native_error_is_would_block(int) { return false; }
bool native_error_is_emfile(int) { return false; }
bool native_error_is_accept_transient(int) { return false; }
int native_recv(int, void *, int) { return -1; }
int native_send(int, void *, int) { return -1; }
}

#endif