#ifndef AZAHAR_XBOX_COMPAT_IFADDRS_H
#define AZAHAR_XBOX_COMPAT_IFADDRS_H

// Port shim over xsdk's <ifaddrs.h>. BSD/Linux expose ifa_broadaddr as an alias of
// ifa_dstaddr; Azahar's SoC service reads it.
#include_next <ifaddrs.h>

#define ifa_broadaddr ifa_dstaddr

#endif