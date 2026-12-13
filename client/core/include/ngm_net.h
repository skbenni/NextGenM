/* Minimal non-blocking UDP layer. POSIX (PS5 payload SDK, Linux, Xbox/PC via
 * GDK/Win32) – the only file that touches the OS socket API. */
#ifndef NGM_NET_H
#define NGM_NET_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef intptr_t ngm_sock;
#define NGM_SOCK_INVALID ((ngm_sock)-1)

/* Opaque socket address (big enough for sockaddr_storage). */
typedef struct ngm_addr {
    union { uint64_t align; unsigned char data[128]; } u;
    int len;
} ngm_addr;

int ngm_net_init(void);
void ngm_net_shutdown(void);

/* Resolves a host name or IP literal (IPv4/IPv6). Blocking. */
int ngm_net_resolve(const char *host, uint16_t port, ngm_addr *out);

/* Opens a non-blocking UDP socket for the address family of `peer`. */
int ngm_net_open(const ngm_addr *peer, ngm_sock *out);
void ngm_net_close(ngm_sock s);

/* Returns bytes sent or < 0. */
int ngm_net_send(ngm_sock s, const ngm_addr *to, const void *buf, size_t len);
/* Returns bytes received, 0 if nothing is waiting, < 0 on error. */
int ngm_net_recv(ngm_sock s, void *buf, size_t cap, ngm_addr *from);

int ngm_addr_equal(const ngm_addr *a, const ngm_addr *b);
void ngm_addr_to_string(const ngm_addr *a, char *buf, size_t cap);

#ifdef __cplusplus
}
#endif
#endif
