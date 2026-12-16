#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <netdb.h>
#include <net/if.h>

#include <cerrno>
#include <cstdio>
#include <cstring>

extern "C" {

const struct in6_addr in6addr_any = {};

int getnameinfo(const struct sockaddr* sa, socklen_t salen, char* host, socklen_t hostlen,
                char* serv, socklen_t servlen, int flags) {
    (void)salen;
    if (!sa) {
        return EAI_FAIL;
    }
    if (host && hostlen > 0) {
        host[0] = '\0';
        if (sa->sa_family == AF_INET) {
            const auto* sin = reinterpret_cast<const sockaddr_in*>(sa);
            if (!inet_ntop(AF_INET, &sin->sin_addr, host, hostlen)) {
                if (!(flags & NI_NUMERICHOST)) {
                    return EAI_FAIL;
                }
                return EAI_SYSTEM;
            }
        } else {
            return EAI_FAMILY;
        }
    }
    if (serv && servlen > 0) {
        serv[0] = '\0';
        if (sa->sa_family == AF_INET) {
            const auto* sin = reinterpret_cast<const sockaddr_in*>(sa);
            std::snprintf(serv, servlen, "%u", static_cast<unsigned>(ntohs(sin->sin_port)));
        } else {
            return EAI_FAMILY;
        }
    }
    return 0;
}

static hostent g_hostent;
static char* g_host_aliases[1];
static char* g_host_addrs[2];
static in_addr g_host_addr;
static char g_host_name[256];
int h_errno = 0;

static hostent* azahar_hostent_numeric(const char* name, const in_addr* addr) {
    if (name) {
        std::strncpy(g_host_name, name, sizeof(g_host_name) - 1);
        g_host_name[sizeof(g_host_name) - 1] = '\0';
        g_hostent.h_name = g_host_name;
    } else {
        g_host_name[0] = '\0';
        g_hostent.h_name = g_host_name;
    }
    g_host_aliases[0] = nullptr;
    g_host_addrs[0] = reinterpret_cast<char*>(&g_host_addr);
    g_host_addrs[1] = nullptr;
    g_host_addr = *addr;
    g_hostent.h_aliases = g_host_aliases;
    g_hostent.h_addrtype = AF_INET;
    g_hostent.h_length = sizeof(in_addr);
    g_hostent.h_addr_list = g_host_addrs;
    h_errno = 0;
    return &g_hostent;
}

struct hostent* gethostbyname(const char* name) {
    if (!name) {
        h_errno = HOST_NOT_FOUND;
        return nullptr;
    }
    in_addr addr{};
    if (inet_pton(AF_INET, name, &addr) == 1) {
        return azahar_hostent_numeric(name, &addr);
    }
    // xsdk/XAM provides no DNS resolver here; fail explicitly.
    h_errno = HOST_NOT_FOUND;
    return nullptr;
}

struct hostent* gethostbyaddr(const void* addr, socklen_t len, int type) {
    if (!addr || type != AF_INET || len < static_cast<socklen_t>(sizeof(in_addr))) {
        h_errno = HOST_NOT_FOUND;
        return nullptr;
    }
    in_addr in{};
    std::memcpy(&in, addr, sizeof(in));
    char buf[INET_ADDRSTRLEN] = {};
    inet_ntop(AF_INET, &in, buf, sizeof(buf));
    return azahar_hostent_numeric(buf, &in);
}

in_addr_t inet_addr(const char* cp) {
    if (!cp) {
        return INADDR_NONE;
    }
    in_addr addr{};
    if (inet_pton(AF_INET, cp, &addr) != 1) {
        return INADDR_NONE;
    }
    return addr.s_addr;
}

char* inet_ntoa(struct in_addr in) {
    static char buf[INET_ADDRSTRLEN];
    if (!inet_ntop(AF_INET, &in, buf, sizeof(buf))) {
        std::strncpy(buf, "0.0.0.0", sizeof(buf) - 1);
        buf[sizeof(buf) - 1] = '\0';
    }
    return buf;
}

int sockatmark(int s) {
    (void)s;
    errno = ENOTSUP;
    return -1;
}

unsigned int if_nametoindex(const char* ifname) {
    if (!ifname) {
        return 0;
    }
    if (std::strcmp(ifname, "eth0") == 0 || std::strcmp(ifname, "lo") == 0) {
        return 1;
    }
    return 0;
}

char* if_indextoname(unsigned int ifindex, char* ifname) {
    if (!ifname) {
        errno = ENXIO;
        return nullptr;
    }
    if (ifindex == 1) {
        std::strncpy(ifname, "eth0", IF_NAMESIZE - 1);
        ifname[IF_NAMESIZE - 1] = '\0';
        return ifname;
    }
    errno = ENXIO;
    return nullptr;
}

ssize_t sendmsg(int sockfd, const struct msghdr* msg, int flags) {
    (void)sockfd;
    (void)msg;
    (void)flags;
    errno = ENOTSUP;
    return -1;
}

ssize_t recvmsg(int sockfd, struct msghdr* msg, int flags) {
    (void)sockfd;
    (void)msg;
    (void)flags;
    errno = ENOTSUP;
    return -1;
}

} // extern "C"
