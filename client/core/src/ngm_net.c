#include "ngm_net.h"
#include "ngm_protocol.h"

#include <stdio.h>
#include <string.h>

#ifdef _WIN32
#  include <winsock2.h>
#  include <ws2tcpip.h>
#  define NGM_CLOSE closesocket
typedef int ngm_socklen;
#else
#  include <arpa/inet.h>
#  include <errno.h>
#  include <fcntl.h>
#  include <netdb.h>
#  include <netinet/in.h>
#  include <sys/socket.h>
#  include <unistd.h>
#  define NGM_CLOSE close
typedef socklen_t ngm_socklen;
#endif

int ngm_net_init(void) {
#ifdef _WIN32
    WSADATA d;
    return WSAStartup(MAKEWORD(2, 2), &d) == 0 ? NGM_OK : NGM_ERR_NET;
#else
    return NGM_OK;
#endif
}

void ngm_net_shutdown(void) {
#ifdef _WIN32
    WSACleanup();
#endif
}

int ngm_net_resolve(const char *host, uint16_t port, ngm_addr *out) {
    struct addrinfo hints, *res = NULL, *it;
    char portstr[8];
    int rc = NGM_ERR_RESOLVE;
    if (!host || !*host || !out) return NGM_ERR_ARG;
    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_DGRAM;
    hints.ai_protocol = IPPROTO_UDP;
    snprintf(portstr, sizeof(portstr), "%u", (unsigned)port);
    if (getaddrinfo(host, portstr, &hints, &res) != 0 || !res) return NGM_ERR_RESOLVE;
    /* Prefer IPv4: most home servers and consoles have it. */
    for (it = res; it; it = it->ai_next)
        if (it->ai_family == AF_INET) break;
    if (!it) it = res;
    if ((size_t)it->ai_addrlen <= sizeof(out->u.data)) {
        memset(out, 0, sizeof(*out));
        memcpy(out->u.data, it->ai_addr, it->ai_addrlen);
        out->len = (int)it->ai_addrlen;
        rc = NGM_OK;
    }
    freeaddrinfo(res);
    return rc;
}

int ngm_net_open(const ngm_addr *peer, ngm_sock *out) {
    const struct sockaddr *sa = (const struct sockaddr *)peer->u.data;
#ifdef _WIN32
    u_long nb = 1;
    SOCKET s = socket(sa->sa_family, SOCK_DGRAM, IPPROTO_UDP);
    if (s == INVALID_SOCKET) return NGM_ERR_NET;
    if (ioctlsocket(s, FIONBIO, &nb) != 0) { closesocket(s); return NGM_ERR_NET; }
    {
        /* Do not report ICMP "port unreachable" as recv errors. */
        BOOL off = FALSE;
        DWORD ret = 0;
        WSAIoctl(s, _WSAIOW(IOC_VENDOR, 12) /* SIO_UDP_CONNRESET */, &off, sizeof(off), NULL, 0, &ret, NULL, NULL);
    }
    *out = (ngm_sock)s;
#else
    int s = socket(sa->sa_family, SOCK_DGRAM, IPPROTO_UDP);
    int fl;
    if (s < 0) return NGM_ERR_NET;
    fl = fcntl(s, F_GETFL, 0);
    if (fl < 0 || fcntl(s, F_SETFL, fl | O_NONBLOCK) < 0) { close(s); return NGM_ERR_NET; }
    *out = (ngm_sock)s;
#endif
    return NGM_OK;
}

void ngm_net_close(ngm_sock s) {
    if (s != NGM_SOCK_INVALID) NGM_CLOSE(s);
}

int ngm_net_send(ngm_sock s, const ngm_addr *to, const void *buf, size_t len) {
    int n = (int)sendto(s, (const char *)buf, (int)len, 0, (const struct sockaddr *)to->u.data, (ngm_socklen)to->len);
    return n < 0 ? NGM_ERR_NET : n;
}

int ngm_net_recv(ngm_sock s, void *buf, size_t cap, ngm_addr *from) {
    ngm_socklen alen = (ngm_socklen)sizeof(from->u.data);
    int n = (int)recvfrom(s, (char *)buf, (int)cap, 0, (struct sockaddr *)from->u.data, &alen);
    if (n < 0) {
#ifdef _WIN32
        int e = WSAGetLastError();
        if (e == WSAEWOULDBLOCK || e == WSAECONNRESET || e == WSAEMSGSIZE) return 0;
#else
        if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR || errno == ECONNREFUSED) return 0;
#endif
        return NGM_ERR_NET;
    }
    from->len = (int)alen;
    return n;
}

int ngm_addr_equal(const ngm_addr *a, const ngm_addr *b) {
    const struct sockaddr *sa = (const struct sockaddr *)a->u.data, *sb = (const struct sockaddr *)b->u.data;
    if (sa->sa_family != sb->sa_family) return 0;
    if (sa->sa_family == AF_INET) {
        const struct sockaddr_in *x = (const struct sockaddr_in *)sa, *y = (const struct sockaddr_in *)sb;
        return x->sin_port == y->sin_port && x->sin_addr.s_addr == y->sin_addr.s_addr;
    }
    if (sa->sa_family == AF_INET6) {
        const struct sockaddr_in6 *x = (const struct sockaddr_in6 *)sa, *y = (const struct sockaddr_in6 *)sb;
        return x->sin6_port == y->sin6_port && memcmp(&x->sin6_addr, &y->sin6_addr, sizeof(x->sin6_addr)) == 0;
    }
    return 0;
}

void ngm_addr_to_string(const ngm_addr *a, char *buf, size_t cap) {
    const struct sockaddr *sa = (const struct sockaddr *)a->u.data;
    char ip[64] = "?";
    unsigned port = 0;
    if (!cap) return;
    if (sa->sa_family == AF_INET) {
        const struct sockaddr_in *x = (const struct sockaddr_in *)sa;
        inet_ntop(AF_INET, (void *)&x->sin_addr, ip, sizeof(ip));
        port = ntohs(x->sin_port);
        snprintf(buf, cap, "%s:%u", ip, port);
    } else if (sa->sa_family == AF_INET6) {
        const struct sockaddr_in6 *x = (const struct sockaddr_in6 *)sa;
        inet_ntop(AF_INET6, (void *)&x->sin6_addr, ip, sizeof(ip));
        port = ntohs(x->sin6_port);
        snprintf(buf, cap, "[%s]:%u", ip, port);
    } else {
        snprintf(buf, cap, "?");
    }
}
