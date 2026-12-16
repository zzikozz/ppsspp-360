#ifndef AZAHAR_XBOX_COMPAT_POLL_H
#define AZAHAR_XBOX_COMPAT_POLL_H

// Port shim over xsdk's <poll.h>. xsdk defines the common POLL* events; Azahar's SoC
// poll translation also references the norm/band variants. Add them with Linux's bits.
#include_next <poll.h>

#define POLLRDNORM 0x040
#define POLLRDBAND 0x080
#define POLLWRNORM 0x100
#define POLLWRBAND 0x200

#endif