#include <sys/ioctl.h>
#include <sys/types.h>
#include <sys/time.h>
#include <sys/times.h>
#include <sys/mman.h>

#include <cerrno>
#include <csignal>
#include <cstddef>

extern "C" {

int pthread_sigmask(int how, const sigset_t* set, sigset_t* oldset) {
    (void)how;
    (void)set;
    (void)oldset;
    // xsdk/Xenon has no full POSIX signal mask support in this port context.
    return 0;
}

int pause(void) {
    errno = EINTR;
    return -1;
}

int pipe(int pipefd[2]) {
    (void)pipefd;
    errno = ENOSYS;
    return -1;
}

int dup(int oldfd) {
    (void)oldfd;
    errno = ENOSYS;
    return -1;
}

clock_t times(struct tms* buf) {
    if (buf) {
        buf->tms_utime = 0;
        buf->tms_stime = 0;
        buf->tms_cutime = 0;
        buf->tms_cstime = 0;
    }
    errno = ENOSYS;
    return static_cast<clock_t>(-1);
}

// POSIX shared memory is not implemented by xsdk. Report failure so callers
// (MemArenaPosix) fall back to tmpfs/malloc.
int shm_open(const char *name, int oflag, mode_t mode) {
    (void)name; (void)oflag; (void)mode;
    errno = ENOSYS;
    return -1;
}
int shm_unlink(const char *name) {
    (void)name;
    errno = ENOSYS;
    return -1;
}

} // extern "C"
