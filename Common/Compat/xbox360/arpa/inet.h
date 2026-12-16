#ifndef AZAHAR_XBOX_COMPAT_ARPA_INET_H
#define AZAHAR_XBOX_COMPAT_ARPA_INET_H

// Port shim over xsdk's <arpa/inet.h> (inet_pton/inet_ntop only). Azahar's SoC service
// uses the legacy inet_addr/inet_ntoa; declare them. Link-time gaps until implemented.
#include_next <arpa/inet.h>

#ifdef __cplusplus
extern "C" {
#endif

in_addr_t inet_addr(const char* cp);
char* inet_ntoa(struct in_addr in);

#ifdef __cplusplus
}
#endif

#endif