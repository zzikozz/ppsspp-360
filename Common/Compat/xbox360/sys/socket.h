#ifndef AZAHAR_XBOX_COMPAT_SYS_SOCKET_H
#define AZAHAR_XBOX_COMPAT_SYS_SOCKET_H

// Port shim over xsdk's IPv4-only socket layer (Winsock's numbers). Adds the address
// family and socket options Azahar's SoC translation table references; an IPv6 socket
// still fails at runtime because XAM has no IPv6.
#include_next <sys/socket.h>

#define AF_INET6 23
#ifndef PF_INET6
#define PF_INET6 AF_INET6
#endif

#ifndef SOCK_RAW
#define SOCK_RAW 3
#endif
#ifndef SOCK_SEQPACKET
#define SOCK_SEQPACKET 5
#endif

#define SO_DEBUG     0x0001
#define SO_DONTROUTE 0x0010
#define SO_OOBINLINE 0x0100
#define SO_SNDLOWAT  0x1003
#define SO_RCVLOWAT  0x1004

#define MSG_DONTROUTE 0x04
#define MSG_EOR       0x80
#define MSG_DONTWAIT  0x40

#ifndef MSG_TRUNC
#define MSG_TRUNC     0x20
#endif

#ifndef MSG_CTRUNC
#define MSG_CTRUNC    0x08
#endif
#ifndef MSG_WAITALL
#define MSG_WAITALL   0x100
#endif
#ifndef AF_UNIX
#define AF_UNIX       1
#endif
#ifndef SOCK_RDM
#define SOCK_RDM      4
#endif
#ifndef SO_ACCEPTCONN
#define SO_ACCEPTCONN 0x1E
#endif
#ifndef ESOCKTNOSUPPORT
#define ESOCKTNOSUPPORT 94
#endif
#ifndef SD_RECEIVE
#define SD_RECEIVE    0
#endif
#ifndef SD_SEND
#define SD_SEND       1
#endif
#ifndef SD_BOTH
#define SD_BOTH       2
#endif

// newlib hides ESHUTDOWN behind __LINUX_ERRNO_EXTENSIONS__; Boost.Asio references it.
#ifndef ESHUTDOWN
#define ESHUTDOWN 110
#endif

// Boost.Asio's POSIX path expects the system msghdr (its fallback is Windows-only) and
// calls sendmsg/recvmsg. xsdk has neither; declare them so Asio compiles. Link-time gaps.
#include <sys/uio.h>
struct msghdr {
    void* msg_name;
    socklen_t msg_namelen;
    struct iovec* msg_iov;
    int msg_iovlen;
    void* msg_control;
    socklen_t msg_controllen;
    int msg_flags;
};

#ifdef __cplusplus
extern "C" {
#endif

// xsdk has no sockatmark; Azahar's SoC service calls it. Link-time gap until implemented.
int sockatmark(int fd);
ssize_t recvmsg(int fd, struct msghdr* msg, int flags);
ssize_t sendmsg(int fd, const struct msghdr* msg, int flags);
// Boost.Asio's reactor wakeup uses a socketpair. Link-time gap until implemented.
int socketpair(int domain, int type, int protocol, int sv[2]);

#ifdef __cplusplus
}
#endif

#endif