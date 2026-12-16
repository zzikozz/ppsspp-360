#ifndef AZAHAR_XBOX_COMPAT_NETINET_TCP_H
#define AZAHAR_XBOX_COMPAT_NETINET_TCP_H

// Port shim over xsdk's <netinet/tcp.h> (adds TCP_MAXSEG used by NetInetConstants).
#include_next <netinet/tcp.h>

#ifndef TCP_MAXSEG
#define TCP_MAXSEG 2
#endif
#ifndef TCP_KEEPALIVE
#define TCP_KEEPALIVE 4
#endif
#ifndef TCP_KEEPINTVL
#define TCP_KEEPINTVL 5
#endif
#ifndef TCP_KEEPCNT
#define TCP_KEEPCNT 6
#endif

#endif