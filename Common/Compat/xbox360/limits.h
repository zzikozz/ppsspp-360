#ifndef AZAHAR_XBOX_COMPAT_LIMITS_H
#define AZAHAR_XBOX_COMPAT_LIMITS_H

// newlib's <limits.h> lacks PATH_MAX; provide it for PSPLoaders.
#include_next <limits.h>

#ifndef PATH_MAX
#define PATH_MAX 4096
#endif

#endif