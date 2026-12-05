// newlib syscalls for the qemu-ppc64abi32 harness. The console gets these from xsdk;
// here they are raw `sc` calls, which qemu translates to host syscalls.

#include <errno.h>
#include <fcntl.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

extern long sys_write(int fd, const void* buf, unsigned long len);
extern long sys_read(int fd, void* buf, unsigned long len);
extern long sys_open(const char* path, int flags, int mode);
extern long sys_close(int fd);
extern long sys_lseek(int fd, int offset, int whence);
extern long sys_mkdir(const char* path, int mode);
extern void sys_exit(int code);
extern void* sys_mmap2(void* addr, unsigned long len, int prot, int flags, int fd, int off);

// -nostartfiles means the CRT does not define these. The EH frame array is empty because
// the tests are built with -fno-exceptions; _init just needs a valid pointer to register.
void* __dso_handle = 0;
char __EH_FRAME_BEGIN__[0] = {};
char __EH_FRAME_END__[0] = {};
char __EH_FRAME_HDR_BEGIN__[0] = {};

// The JIT pool: PROT_READ|PROT_WRITE|PROT_EXEC, MAP_PRIVATE|MAP_ANONYMOUS.
void* host_mmap_exec(unsigned long size) {
    return sys_mmap2(0, size, 7, 0x22, -1, 0);
}

static long translate(long res) {
    if (res < 0 && res > -4096) {
        errno = (int)(-res);
        return -1;
    }
    return res;
}

int write(int fd, const void* buf, size_t len) {
    return (int)translate(sys_write(fd, buf, len));
}

int read(int fd, void* buf, size_t len) {
    return (int)translate(sys_read(fd, buf, len));
}

static int open_wrap(const char* path, int flags, int mode) {
    long r = sys_open(path, flags, mode);
    // qemu-ppc64abi32 returns +errno on error (CR bit ignored by our wrapper).
    // Valid first file fds are >=3 (0/1/2 are stdio), so r < 3 means error.
    if (r < 3) {
        errno = (int)(r == 0 ? 13 : r);
        return -1;
    }
    return (int)r;
}

int open(const char* path, int flags, ...) {
    int mode = 0;
    __builtin_va_list ap;
    __builtin_va_start(ap, flags);
    if (flags & O_CREAT) {
        mode = __builtin_va_arg(ap, int);
    }
    __builtin_va_end(ap);
    return open_wrap(path, flags, mode);
}

int _open(const char* path, int flags, ...) {
    int mode = 0;
    __builtin_va_list ap;
    __builtin_va_start(ap, flags);
    if (flags & O_CREAT) {
        mode = __builtin_va_arg(ap, int);
    }
    __builtin_va_end(ap);
    return open_wrap(path, flags, mode);
}

int close(int fd) {
    return (int)translate(sys_close(fd));
}

int _close(int fd) {
    return (int)translate(sys_close(fd));
}

long lseek(int fd, long offset, int whence) {
    return translate(sys_lseek(fd, (int)offset, whence));
}

long _lseek(int fd, long offset, int whence) {
    return translate(sys_lseek(fd, (int)offset, whence));
}

static int fill_stat(int fd, struct stat* st) {
    memset(st, 0, sizeof(*st));
    st->st_mode = S_IFREG | 0644;
    long cur = sys_lseek(fd, 0, SEEK_CUR);
    long size = sys_lseek(fd, 0, SEEK_END);
    if (size >= 0) {
        st->st_size = size;
    }
    if (cur >= 0) {
        sys_lseek(fd, (int)cur, SEEK_SET);
    }
    return 0;
}

int fstat(int fd, struct stat* st) {
    return fill_stat(fd, st);
}

int _fstat(int fd, struct stat* st) {
    return fill_stat(fd, st);
}

int stat(const char* path, struct stat* st) {
    int fd = open(path, O_RDONLY);
    if (fd < 0) return -1;
    fill_stat(fd, st);
    close(fd);
    return 0;
}

int _stat(const char* path, struct stat* st) {
    return stat(path, st);
}

int mkdir(const char* path, mode_t mode) {
    return (int)translate(sys_mkdir(path, (int)mode));
}

int _mkdir(const char* path, mode_t mode) {
    return (int)translate(sys_mkdir(path, (int)mode));
}

int gettimeofday(struct timeval* tv, void* tz) {
    (void)tz;
    if (tv) {
        tv->tv_sec = 0;
        tv->tv_usec = 0;
    }
    return 0;
}

int _gettimeofday(struct timeval* tv, void* tz) {
    return gettimeofday(tv, tz);
}

int clock_gettime(clockid_t clk, struct timespec* tp) {
    (void)clk;
    if (tp) {
        tp->tv_sec = 0;
        tp->tv_nsec = 0;
    }
    return 0;
}

int _clock_gettime(clockid_t clk, struct timespec* tp) {
    return clock_gettime(clk, tp);
}

int isatty(int fd) {
    (void)fd;
    return 1;
}

int kill(int pid, int sig) {
    (void)pid;
    (void)sig;
    return 0;
}

int getpid(void) {
    return 1;
}

// newlib's stdio is built with __XSDK__, so it references pthread cancellation.
int pthread_setcancelstate(int state, int* old) {
    (void)state;
    if (old != 0) {
        *old = 0;
    }
    return 0;
}

static char* heap_end;

void* sbrk(ptrdiff_t increment) {
    if (heap_end == 0) {
        // 1 GiB heap at a low hint (guest RAM + page tables + host need room above).
        heap_end = (char*)sys_mmap2((void*)0x10000000, 1024u << 20, 3, 0x22, -1, 0);
    }
    char* const previous = heap_end;
    heap_end += increment;
    return (void*)previous;
}

void _exit(int code) {
    sys_exit(code);
    for (;;) {
    }
}

extern void __register_frame_info(const void* p, void* dso);
void _init(void) {
    __register_frame_info(__EH_FRAME_BEGIN__, &__dso_handle);
}
void _fini(void) {}
