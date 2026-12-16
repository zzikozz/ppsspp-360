#ifndef AZAHAR_XBOX_COMPAT_SYS_IOCTL_H
#define AZAHAR_XBOX_COMPAT_SYS_IOCTL_H

// Boost.Asio queries FIONREAD through ioctl(). xsdk sets non-blocking through fcntl
// (FIONBIO) instead and has no general ioctl; declare it here so Asio compiles. The
// numbers are Winsock's, as xsdk's socket layer uses.
#define FIONREAD 0x4004667F
#define FIONBIO  0x8004667E

#ifdef __cplusplus
extern "C" {
#endif

int ioctl(int fd, unsigned long request, ...);

#ifdef __cplusplus
}
#endif

#endif