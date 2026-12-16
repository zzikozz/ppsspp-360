#include <sys/ioctl.h>

#include <cerrno>
#include <cstdarg>

extern "C" {

int ioctl(int fd, unsigned long request, ...) {
    (void)fd;
    va_list ap;
    va_start(ap, request);
    void* argp = va_arg(ap, void*);
    va_end(ap);

    if (request == FIONREAD) {
        if (argp) {
            *static_cast<int*>(argp) = 0;
        }
        // xsdk exposes no portable bytes-available query here; report 0 rather than
        // inventing data. Callers that rely on exact FIONREAD may need platform work.
        return 0;
    }
    (void)argp;
    errno = ENOTSUP;
    return -1;
}

} // extern "C"
