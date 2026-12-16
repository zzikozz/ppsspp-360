#ifndef AZAHAR_XBOX_COMPAT_NETINET_IN_H
#define AZAHAR_XBOX_COMPAT_NETINET_IN_H

// Port shim over xsdk's IPv4 <netinet/in.h>. Adds the IPv6 address layout and the
// IP-level options Azahar's SoC table references so the guest-address translation
// compiles; the console stays IPv4-only at runtime.
#include_next <netinet/in.h>

#include <stdint.h>

struct in6_addr {
    union {
        uint8_t s6_addr[16];
        uint16_t s6_addr16[8];
        uint32_t s6_addr32[4];
    };
};

#ifdef __cplusplus
extern "C" {
#endif
extern const struct in6_addr in6addr_any;
#ifdef __cplusplus
}
#endif

#define IN6_IS_ADDR_V4MAPPED(a) \
    ((((const uint32_t *)(a))[0] == 0) && (((const uint32_t *)(a))[1] == 0) && \
     (((const uint32_t *)(a))[2] == 0x0000ffffU))

struct ip_mreqn {
    struct in_addr imr_multiaddr;
    struct in_addr imr_address;
    int imr_ifindex;
};

#ifndef IPPROTO_IGMP
#define IPPROTO_IGMP 2
#endif
#ifndef IPPROTO_EGP
#define IPPROTO_EGP  8
#endif
#ifndef IPPROTO_PUP
#define IPPROTO_PUP  12
#endif
#ifndef IPPROTO_IDP
#define IPPROTO_IDP  22
#endif
#ifndef IPPROTO_RAW
#define IPPROTO_RAW  255
#endif
#ifndef IP_OPTIONS
#define IP_OPTIONS   4
#endif
#ifndef IP_HDRINCL
#define IP_HDRINCL   3
#endif

struct sockaddr_in6 {
    sa_family_t sin6_family;
    in_port_t sin6_port;
    uint32_t sin6_flowinfo;
    struct in6_addr sin6_addr;
    uint32_t sin6_scope_id;
};

// Multicast group requests; Boost.Asio typedefs ip_mreq / ipv6_mreq.
struct ip_mreq {
    struct in_addr imr_multiaddr;
    struct in_addr imr_interface;
};

struct ipv6_mreq {
    struct in6_addr ipv6mr_multiaddr;
    unsigned int ipv6mr_interface;
};

enum { IPPROTO_IPV6 = 41 };

#define IPPROTO_ICMP   1
#define IPPROTO_ICMPV6 58

#define IPV6_V6ONLY          26
#define IPV6_UNICAST_HOPS    16
#define IPV6_MULTICAST_IF    17
#define IPV6_MULTICAST_HOPS  18
#define IPV6_MULTICAST_LOOP  19
#define IPV6_JOIN_GROUP      20
#define IPV6_LEAVE_GROUP     21

#define IN6_IS_ADDR_LINKLOCAL(a) \
    (((a)->s6_addr[0] == 0xfe) && (((a)->s6_addr[1] & 0xc0) == 0x80))

#define INET6_ADDRSTRLEN 46

#define IP_TOS             1
#define IP_TTL             2
#define IP_MULTICAST_IF    32
#define IP_MULTICAST_TTL   33
#define IP_MULTICAST_LOOP  34
#define IP_ADD_MEMBERSHIP  35
#define IP_DROP_MEMBERSHIP 36

#endif