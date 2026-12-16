#ifndef AZAHAR_XBOX_COMPAT_SYS_UN_H
#define AZAHAR_XBOX_COMPAT_SYS_UN_H

// Unix-domain sockets do not exist on the console, but httplib and Boost.Asio reference
// the family and address layout. Declare them so those headers compile; socket() fails
// at runtime.
#include <sys/socket.h>

#define AF_UNIX  1
#define AF_LOCAL AF_UNIX

struct sockaddr_un {
    sa_family_t sun_family;
    char sun_path[108];
};

#endif