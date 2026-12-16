#ifndef AZAHAR_XBOX_COMPAT_NET_IF_H
#define AZAHAR_XBOX_COMPAT_NET_IF_H

// Port shim over xsdk's <net/if.h> (interface flags only). Boost.Asio sizes its IPv6
// address strings with IF_NAMESIZE.
#include_next <net/if.h>

#define IF_NAMESIZE 16
#ifndef IFNAMSIZ
#define IFNAMSIZ 16
#endif

#ifndef SIOCGIFADDR
#define SIOCGIFADDR 0x8915
#endif

struct ifreq {
    char ifr_name[IFNAMSIZ];
    union {
        struct sockaddr ifr_addr;
        char ifr_buf[24];
    };
};

// Boost.Asio maps interface names to indices. xsdk has one interface ("eth0"); these are
// link-time gaps until implemented over XAM.
#ifdef __cplusplus
extern "C" {
#endif

char* if_indextoname(unsigned int index, char* name);
unsigned int if_nametoindex(const char* name);

#ifdef __cplusplus
}
#endif

#endif