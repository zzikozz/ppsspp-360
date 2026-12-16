#ifndef AZAHAR_XBOX_COMPAT_SYS_UIO_H
#define AZAHAR_XBOX_COMPAT_SYS_UIO_H

// Scatter/gather I/O vectors for Boost.Asio. xsdk has no readv/writev; declare them so
// Asio compiles. A title that uses scatter/gather would need them implemented over XAM.
#include <sys/types.h>

struct iovec {
    void* iov_base;
    size_t iov_len;
};

#ifdef __cplusplus
extern "C" {
#endif

ssize_t readv(int fd, const struct iovec* iov, int iovcnt);
ssize_t writev(int fd, const struct iovec* iov, int iovcnt);

#ifdef __cplusplus
}
#endif

#endif