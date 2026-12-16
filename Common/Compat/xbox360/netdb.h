#ifndef AZAHAR_XBOX_COMPAT_NETDB_H
#define AZAHAR_XBOX_COMPAT_NETDB_H

// Port shim over xsdk's <netdb.h>. xsdk has getaddrinfo but no getnameinfo nor the
// NI_* flags; Azahar's SoC service calls getnameinfo and httplib uses NI_MAXHOST /
// NI_NUMERICHOST. Declare them so those TUs compile. getnameinfo is a link-time gap
// until xsdk implements it over XAM.
#include_next <netdb.h>

#define NI_MAXHOST    1025
#define NI_MAXSERV    32
#define NI_NOFQDN     1
#define NI_NUMERICHOST 2
#define NI_NAMEREQD   4
#define NI_NUMERICSERV 8
#define NI_DGRAM      16

// Traditional h_errno values; Boost.Asio's netdb_errors enum references them.
#define HOST_NOT_FOUND 1
#define TRY_AGAIN      2
#define NO_RECOVERY    3
#define NO_DATA        4
#define AI_ADDRCONFIG  0x0020

// Legacy name lookup; Azahar's SoC service calls gethostbyname/gethostbyaddr. xsdk has
// only getaddrinfo, so these are link-time gaps until implemented over XAM.
struct hostent {
    char* h_name;
    char** h_aliases;
    int h_addrtype;
    int h_length;
    char** h_addr_list;
};
#define h_addr h_addr_list[0]

#ifdef __cplusplus
extern "C" {
#endif

int getnameinfo(const struct sockaddr* sa, socklen_t salen, char* host, socklen_t hostlen,
                char* serv, socklen_t servlen, int flags);
struct hostent* gethostbyname(const char* name);
struct hostent* gethostbyaddr(const void* addr, socklen_t len, int type);

#ifdef __cplusplus
}
#endif

#endif