#include "vfs_internal.h"

/* ============================================================================
 * Unix Domain Socket Redirection (Wayland / Hyprland / PulseAudio IPC)
 * ============================================================================ */

static int translate_sockaddr_un(const struct sockaddr *addr, socklen_t addrlen,
                                 struct sockaddr_un *out_sun, socklen_t *out_len,
                                 int *out_dirfd) {
    if (out_dirfd) *out_dirfd = -1;
    if (!addr || addr->sa_family != AF_UNIX || addrlen <= sizeof(sa_family_t)) {
        return 0;
    }
    const struct sockaddr_un *sun = (const struct sockaddr_un *)addr;
    if (sun->sun_path[0] == '\0') {
        return 0;
    }
    char orig[sizeof(sun->sun_path) + 1];
    size_t max_path = addrlen - offsetof(struct sockaddr_un, sun_path);
    if (max_path > sizeof(sun->sun_path)) max_path = sizeof(sun->sun_path);
    memcpy(orig, sun->sun_path, max_path);
    orig[max_path] = '\0';

    if (orig[0] != '/') return 0;

    char tbuf[PATH_MAX];
    const char *tpath = translate_path(orig, tbuf, sizeof(tbuf));
    size_t tlen = strlen(tpath);

    if (tlen >= sizeof(out_sun->sun_path)) {
        /* 108-byte sun_path guard (e.g. Hyprland .socket2.sock):
         * open parent dir with O_PATH | O_CLOEXEC and rewrite to /proc/self/fd/<dirfd>/<base> */
        const char *slash = strrchr(tpath, '/');
        if (!slash || slash[1] == '\0') {
            errno = ENAMETOOLONG;
            return -1;
        }
        char parent[PATH_MAX];
        size_t plen = (size_t)(slash - tpath);
        if (plen == 0) {
            parent[0] = '/';
            parent[1] = '\0';
        } else {
            if (plen >= sizeof(parent)) {
                errno = ENAMETOOLONG;
                return -1;
            }
            memcpy(parent, tpath, plen);
            parent[plen] = '\0';
        }
        const char *base = slash + 1;
        int dirfd = real_openat(AT_FDCWD, parent, O_PATH | O_CLOEXEC);
        if (dirfd < 0) {
            return -1;
        }
        char fd_path[sizeof(out_sun->sun_path)];
        int n = snprintf(fd_path, sizeof(fd_path), "/proc/self/fd/%d/%s", dirfd, base);
        if (n < 0 || (size_t)n >= sizeof(out_sun->sun_path)) {
            close(dirfd);
            errno = ENAMETOOLONG;
            return -1;
        }
        memset(out_sun, 0, sizeof(*out_sun));
        out_sun->sun_family = AF_UNIX;
        memcpy(out_sun->sun_path, fd_path, (size_t)n + 1);
        *out_len = (socklen_t)(offsetof(struct sockaddr_un, sun_path) + (size_t)n + 1);
        if (out_dirfd) *out_dirfd = dirfd;
        return 1;
    }

    memset(out_sun, 0, sizeof(*out_sun));
    out_sun->sun_family = AF_UNIX;
    memcpy(out_sun->sun_path, tpath, tlen + 1);
    *out_len = (socklen_t)(offsetof(struct sockaddr_un, sun_path) + tlen + 1);
    return 1;
}

int bind(int sockfd, const struct sockaddr *addr, socklen_t addrlen) {
    resolve_syms();
    struct sockaddr_un sun;
    socklen_t newlen = 0;
    int dirfd = -1;
    int rc = translate_sockaddr_un(addr, addrlen, &sun, &newlen, &dirfd);
    if (rc < 0) return -1;
    if (rc > 0) {
        int res = real_bind(sockfd, (const struct sockaddr *)&sun, newlen);
        int saved = errno;
        if (dirfd >= 0) close(dirfd);
        errno = saved;
        return res;
    }
    return real_bind(sockfd, addr, addrlen);
}

/* TASK-057 Phase 1: AF_UNIX getsockname/getpeername reverse translation —
 * symmetric with bind()/connect(): the kernel returns the HOST-translated
 * sun_path; map it back to the guest path so guests never see the app-data
 * rootfs prefix (matrix §7 getsockname/getpeername row). Abstract sockets
 * (leading NUL) and non-path sockets pass through untouched; *addrlen is left
 * as the kernel set it (PRoot parity — callers read sun_path as a C string). */
static int alw_reverse_sockaddr_un(struct sockaddr *addr, socklen_t addrlen) {
    if (!addr || addrlen < (socklen_t)sizeof(sa_family_t)) return 0;
    if (addr->sa_family != AF_UNIX) return 0;
    struct sockaddr_un *sun = (struct sockaddr_un *)addr;
    if (sun->sun_path[0] != '/') return 0; /* abstract or non-path */
    socklen_t max_path = addrlen - (socklen_t)offsetof(struct sockaddr_un, sun_path);
    if (max_path > (socklen_t)sizeof(sun->sun_path)) {
        max_path = (socklen_t)sizeof(sun->sun_path);
    }
    char orig[sizeof(sun->sun_path) + 1];
    memcpy(orig, sun->sun_path, max_path);
    orig[max_path] = '\0';
    char guest[PATH_MAX];
    reverse_translate_path(orig, guest, sizeof(guest));
    size_t glen = strlen(guest);
    if (glen >= sizeof(sun->sun_path)) return 0; /* unreachable: reverse shortens */
    memcpy(sun->sun_path, guest, glen + 1);
    if (max_path > glen + 1) {
        memset(sun->sun_path + glen + 1, 0, (size_t)(max_path - glen - 1));
    }
    return 1;
}

int getsockname(int sockfd, struct sockaddr *addr, socklen_t *addrlen) {
    resolve_syms();
    int rc = real_getsockname ? real_getsockname(sockfd, addr, addrlen)
                              : (int)raw_syscall6(SYS_getsockname, sockfd, (long)addr,
                                                  (long)addrlen, 0, 0, 0);
    if (rc == 0 && addrlen) alw_reverse_sockaddr_un(addr, *addrlen);
    return rc;
}

int getpeername(int sockfd, struct sockaddr *addr, socklen_t *addrlen) {
    resolve_syms();
    int rc = real_getpeername ? real_getpeername(sockfd, addr, addrlen)
                              : (int)raw_syscall6(SYS_getpeername, sockfd, (long)addr,
                                                  (long)addrlen, 0, 0, 0);
    if (rc == 0 && addrlen) alw_reverse_sockaddr_un(addr, *addrlen);
    return rc;
}

/* ============================================================================
 * DNS nameserver redirect (Chromium / any libc resolver under LD_FAST).
 *
 * glibc's stub resolver reads /etc/resolv.conf through *internal*
 * (__open_nocancel-style) calls that no LD_PRELOAD can interpose. On Android
 * there is no host /etc/resolv.conf at all (/etc -> /system/etc), so the
 * resolver silently falls back to its built-in default nameserver 127.0.0.1:53.
 * Nothing listens there, the kernel answers the UDP probe with ICMP
 * port-unreachable, and every getaddrinfo()/res_query() fails with
 * ECONNREFUSED (errno 111) -- which is what broke page loads in Chromium while
 * raw TCP/UDP worked fine.
 *
 * Fix: when a UDP connect/sendto targets a loopback address on port 53, rewrite
 * it to the first real nameserver from the guest's bind-mounted resolv.conf
 * (exposed to us as <fakefs>/etc/resolv.conf). Only loopback destinations are
 * rewritten, so an explicit nameserver keeps working.
 * ============================================================================ */
#define ALW_DNS_NS_MAX 4
static char g_dns_ns[ALW_DNS_NS_MAX][16];
static int g_dns_ns_count = -1; /* -1 = not parsed yet */

static void alw_load_nameservers(void) {
    g_dns_ns_count = 0;
    if (!g_fakefs_root[0]) return;
    char path[PATH_MAX];
    snprintf(path, sizeof(path), "%s/etc/resolv.conf", g_fakefs_root);
    int fd = (int)raw_syscall6(SYS_openat, AT_FDCWD, (long)path, O_RDONLY | O_CLOEXEC, 0, 0, 0);
    if (fd < 0) return;
    char buf[1024];
    long n = raw_syscall6(SYS_read, fd, (long)buf, sizeof(buf) - 1, 0, 0, 0);
    raw_syscall6(SYS_close, fd, 0, 0, 0, 0, 0);
    if (n <= 0) return;
    buf[n] = '\0';
    char *save = NULL;
    for (char *line = strtok_r(buf, "\n", &save); line && g_dns_ns_count < ALW_DNS_NS_MAX;
         line = strtok_r(NULL, "\n", &save)) {
        char *p = line;
        while (*p == ' ' || *p == '\t') p++;
        if (strncmp(p, "nameserver", 10) != 0) continue;
        p += 10;
        while (*p == ' ' || *p == '\t') p++;
        size_t len = 0;
        while (p[len] && p[len] != ' ' && p[len] != '\t' && p[len] != '\r' && len < 15) len++;
        if (len == 0) continue;
        memcpy(g_dns_ns[g_dns_ns_count], p, len);
        g_dns_ns[g_dns_ns_count][len] = '\0';
        g_dns_ns_count++;
    }
}

static int alw_is_loopback_v4(uint32_t be_addr) {
    /* 127.0.0.0/8 in network byte order */
    return (ntohl(be_addr) >> 24) == 127;
}

/* Returns 1 if out was rewritten to a real nameserver. */
static int alw_redirect_dns(const struct sockaddr *addr, socklen_t addrlen,
                            struct sockaddr_storage *out, socklen_t *outlen) {
    if (!addr || addr->sa_family != AF_INET || addrlen < (socklen_t)sizeof(struct sockaddr_in))
        return 0;
    const struct sockaddr_in *sin = (const struct sockaddr_in *)addr;
    if (ntohs(sin->sin_port) != 53) return 0;
    if (!alw_is_loopback_v4(sin->sin_addr.s_addr)) return 0;
    if (g_dns_ns_count < 0) alw_load_nameservers();
    if (g_dns_ns_count <= 0) return 0;
    struct sockaddr_in *dst = (struct sockaddr_in *)out;
    memset(dst, 0, sizeof(*dst));
    dst->sin_family = AF_INET;
    dst->sin_port = htons(53);
    if (inet_pton(AF_INET, g_dns_ns[0], &dst->sin_addr) != 1) return 0;
    *outlen = sizeof(*dst);
    return 1;
}

/* Shared DNS-redirect bodies for the public connect()/sendto() entry points, so
 * callers that use the standard socket API get the loopback:53 rewrite. (glibc's
 * own stub resolver bypasses these with inlined syscalls -- that path is handled
 * on the browser side by Chromium's AsyncDns client, which reads resolv.conf via
 * open() and is therefore translated by this preload.) */
static int alw_dns_connect(int sockfd, const struct sockaddr *addr, socklen_t addrlen) {
    resolve_syms();
    if (addr && addr->sa_family == AF_INET) {
        struct sockaddr_storage dns;
        socklen_t dnslen = 0;
        if (alw_redirect_dns(addr, addrlen, &dns, &dnslen)) {
            return real_connect(sockfd, (const struct sockaddr *)&dns, dnslen);
        }
    }
    struct sockaddr_un sun;
    socklen_t newlen = 0;
    int dirfd = -1;
    int rc = translate_sockaddr_un(addr, addrlen, &sun, &newlen, &dirfd);
    if (rc < 0) return -1;
    if (rc > 0) {
        int res = real_connect(sockfd, (const struct sockaddr *)&sun, newlen);
        int saved = errno;
        if (dirfd >= 0) close(dirfd);
        errno = saved;
        return res;
    }
    return real_connect(sockfd, addr, addrlen);
}

static ssize_t alw_dns_sendto(int sockfd, const void *buf, size_t len, int flags,
                              const struct sockaddr *dest_addr, socklen_t addrlen) {
    resolve_syms();
    if (dest_addr && dest_addr->sa_family == AF_INET) {
        struct sockaddr_storage dns;
        socklen_t dnslen = 0;
        if (alw_redirect_dns(dest_addr, addrlen, &dns, &dnslen)) {
            return real_sendto ? real_sendto(sockfd, buf, len, flags,
                                             (const struct sockaddr *)&dns, dnslen)
                               : (ssize_t)raw_syscall6(SYS_sendto, sockfd, (long)buf, len,
                                                       flags, (long)&dns, dnslen);
        }
    }
    return real_sendto ? real_sendto(sockfd, buf, len, flags, dest_addr, addrlen)
                       : (ssize_t)raw_syscall6(SYS_sendto, sockfd, (long)buf, len, flags,
                                               (long)dest_addr, addrlen);
}

int connect(int sockfd, const struct sockaddr *addr, socklen_t addrlen) {
    return alw_dns_connect(sockfd, addr, addrlen);
}

ssize_t sendto(int sockfd, const void *buf, size_t len, int flags,
               const struct sockaddr *dest_addr, socklen_t addrlen) {
    return alw_dns_sendto(sockfd, buf, len, flags, dest_addr, addrlen);
}

/* ============================================================================
 * getaddrinfo()/freeaddrinfo() override.
 *
 * glibc's stub resolver issues __open_nocancel("/etc/resolv.conf") and the
 * internal __connect/__sendto/__sendmmsg entry points, none of which go through
 * the PLT and therefore none of which can be interposed. On Android there is no
 * usable host resolv.conf, so the loopback rewrite in alw_dns_sendto() is never
 * reached for name lookups. We resolve hostnames ourselves with a minimal raw
 * UDP DNS client that reads the guest resolv.conf via alw_load_nameservers(),
 * and only fall back to glibc for the cases glibc already handles (numeric
 * hosts, AI_NUMERICHOST, node == NULL, localhost and /etc/hosts entries).
 *
 * Custom addrinfo nodes are tracked in a registry so freeaddrinfo() can tell
 * our allocations apart from glibc's single-block allocations.
 * ============================================================================ */
#define ALW_AI_MAX_RECORDS 16
#define ALW_AI_CANON_MAX 256

typedef struct alw_ai_alloc {
    struct addrinfo ai;
    struct sockaddr_storage sa;
    char canon[ALW_AI_CANON_MAX];
    struct alw_ai_alloc *reg_next;
} alw_ai_alloc_t;

static pthread_mutex_t g_ai_reg_lock = PTHREAD_MUTEX_INITIALIZER;
static alw_ai_alloc_t *g_ai_reg_head = NULL;

static void alw_ai_register(alw_ai_alloc_t *a) {
    pthread_mutex_lock(&g_ai_reg_lock);
    a->reg_next = g_ai_reg_head;
    g_ai_reg_head = a;
    pthread_mutex_unlock(&g_ai_reg_lock);
}

/* Returns 1 when res is one of our nodes and removes the whole chain from the
 * registry. Returns 0 for glibc-allocated chains. */
static int alw_ai_unregister_chain(struct addrinfo *res) {
    int found = 0;
    pthread_mutex_lock(&g_ai_reg_lock);
    for (alw_ai_alloc_t *p = g_ai_reg_head; p; p = p->reg_next) {
        if (&p->ai == res) {
            found = 1;
            break;
        }
    }
    if (found) {
        for (struct addrinfo *cur = res; cur; cur = cur->ai_next) {
            alw_ai_alloc_t **pp = &g_ai_reg_head;
            while (*pp) {
                if (&(*pp)->ai == cur) {
                    *pp = (*pp)->reg_next;
                    break;
                }
                pp = &(*pp)->reg_next;
            }
        }
    }
    pthread_mutex_unlock(&g_ai_reg_lock);
    return found;
}

static struct addrinfo *alw_ai_new(int family, int socktype, int protocol,
                                   uint16_t port, const void *addrbin,
                                   const char *canon) {
    alw_ai_alloc_t *a = (alw_ai_alloc_t *)calloc(1, sizeof(*a));
    if (!a) return NULL;
    if (family == AF_INET) {
        struct sockaddr_in *sin = (struct sockaddr_in *)&a->sa;
        sin->sin_family = AF_INET;
        sin->sin_port = port;
        memcpy(&sin->sin_addr, addrbin, sizeof(sin->sin_addr));
        a->ai.ai_addrlen = sizeof(*sin);
    } else {
        struct sockaddr_in6 *sin6 = (struct sockaddr_in6 *)&a->sa;
        sin6->sin6_family = AF_INET6;
        sin6->sin6_port = port;
        memcpy(&sin6->sin6_addr, addrbin, sizeof(sin6->sin6_addr));
        a->ai.ai_addrlen = sizeof(*sin6);
    }
    a->ai.ai_family = family;
    a->ai.ai_socktype = socktype;
    a->ai.ai_protocol = protocol;
    a->ai.ai_addr = (struct sockaddr *)&a->sa;
    if (canon && canon[0]) {
        snprintf(a->canon, sizeof(a->canon), "%s", canon);
        a->ai.ai_canonname = a->canon;
    }
    alw_ai_register(a);
    return &a->ai;
}

static unsigned int alw_dns_query_id(void) {
    static unsigned int counter = 0;
    unsigned int v = __sync_add_and_fetch(&counter, 1);
    return (unsigned int)((getpid() * 2654435761u) ^ (v * 40503u)) & 0xffffu;
}

/* Skip a (possibly compressed) DNS name, returning the offset just past it. */
static size_t alw_dns_skip_name(const unsigned char *r, size_t n, size_t off) {
    while (off < n) {
        unsigned char c = r[off];
        if ((c & 0xC0) == 0xC0) {
            if (off + 2 > n) return (size_t)-1;
            return off + 2;
        }
        if (c == 0) return off + 1;
        if ((c & 0xC0) != 0) return (size_t)-1;
        off += 1 + (size_t)c;
    }
    return (size_t)-1;
}

/* Query one nameserver for qtype and append parsed records to the arrays.
 * Returns the number of records appended, or -1 on transport/parse failure. */
static int alw_dns_query_ns(const char *name, uint16_t qtype, const char *ns_ip,
                            struct in_addr *v4, int *nv4,
                            struct in6_addr *v6, int *nv6,
                            int max_records) {
    size_t nlen = strlen(name);
    if (nlen == 0 || nlen >= 253) return -1;

    unsigned char q[512];
    memset(q, 0, sizeof(q));
    uint16_t id = (uint16_t)alw_dns_query_id();
    q[0] = (unsigned char)(id >> 8);
    q[1] = (unsigned char)(id & 0xff);
    q[2] = 0x01; /* RD */
    q[5] = 0x01; /* QDCOUNT = 1 */

    size_t off = 12;
    const char *p = name;
    while (*p) {
        const char *dot = strchr(p, '.');
        size_t l = dot ? (size_t)(dot - p) : strlen(p);
        if (l == 0 || l > 63) return -1;
        if (off + 1 + l + 5 > sizeof(q)) return -1;
        q[off++] = (unsigned char)l;
        memcpy(q + off, p, l);
        off += l;
        p = dot ? dot + 1 : p + l;
    }
    q[off++] = 0;
    q[off++] = (unsigned char)(qtype >> 8);
    q[off++] = (unsigned char)(qtype & 0xff);
    q[off++] = 0;
    q[off++] = 1;
    size_t qlen = off;

    int fd = (int)raw_syscall6(SYS_socket, AF_INET, SOCK_DGRAM, 0, 0, 0, 0);
    if (fd < 0) return -1;

    struct timeval tv;
    tv.tv_sec = 2;
    tv.tv_usec = 0;
    raw_syscall6(SYS_setsockopt, fd, SOL_SOCKET, SO_RCVTIMEO, (long)&tv,
                 (long)sizeof(tv), 0);

    struct sockaddr_in dst;
    memset(&dst, 0, sizeof(dst));
    dst.sin_family = AF_INET;
    dst.sin_port = htons(53);
    if (inet_pton(AF_INET, ns_ip, &dst.sin_addr) != 1) {
        raw_syscall6(SYS_close, fd, 0, 0, 0, 0, 0);
        return -1;
    }

    ssize_t sn = (ssize_t)raw_syscall6(SYS_sendto, fd, (long)q, (long)qlen,
                                       MSG_NOSIGNAL, (long)&dst, (long)sizeof(dst));
    if (sn < 0) {
        raw_syscall6(SYS_close, fd, 0, 0, 0, 0, 0);
        return -1;
    }

    unsigned char r[1500];
    socklen_t rl = sizeof(r);
    ssize_t rn = (ssize_t)raw_syscall6(SYS_recvfrom, fd, (long)r, (long)sizeof(r), 0,
                                       (long)&dst, (long)&rl);
    raw_syscall6(SYS_close, fd, 0, 0, 0, 0, 0);
    if (rn < 12) return -1;
    if (r[0] != (unsigned char)(id >> 8) || r[1] != (unsigned char)(id & 0xff))
        return -1;
    if (!(r[2] & 0x80)) return -1; /* QR bit must be set */
    if ((r[3] & 0x0f) != 0) return -1; /* RCODE */

    size_t n = (size_t)rn;
    uint16_t qd = (uint16_t)((r[4] << 8) | r[5]);
    uint16_t an = (uint16_t)((r[6] << 8) | r[7]);
    size_t pos = 12;
    for (uint16_t i = 0; i < qd; i++) {
        pos = alw_dns_skip_name(r, n, pos);
        if (pos == (size_t)-1 || pos + 4 > n) return -1;
        pos += 4; /* qtype + qclass */
    }

    int added = 0;
    for (uint16_t i = 0; i < an; i++) {
        pos = alw_dns_skip_name(r, n, pos);
        if (pos == (size_t)-1 || pos + 10 > n) break;
        uint16_t type = (uint16_t)((r[pos] << 8) | r[pos + 1]);
        uint16_t cls = (uint16_t)((r[pos + 2] << 8) | r[pos + 3]);
        uint16_t rdlen = (uint16_t)((r[pos + 8] << 8) | r[pos + 9]);
        pos += 10;
        if (pos + rdlen > n) break;
        if (cls == 1) {
            if (type == 1 && rdlen == 4 && qtype == 1 && *nv4 < max_records) {
                memcpy(&v4[*nv4], r + pos, 4);
                (*nv4)++;
                added++;
            } else if (type == 28 && rdlen == 16 && qtype == 28 && *nv6 < max_records) {
                memcpy(&v6[*nv6], r + pos, 16);
                (*nv6)++;
                added++;
            }
        }
        pos += rdlen;
    }
    return added;
}

/* Resolve host through the guest nameservers, then the public fallbacks. */
static void alw_lookup_dns(const char *node, int want_v6,
                           struct in_addr *v4, int *nv4,
                           struct in6_addr *v6, int *nv6) {
    *nv4 = 0;
    *nv6 = 0;
    if (g_dns_ns_count < 0) alw_load_nameservers();

    const char *ns[ALW_DNS_NS_MAX + 2];
    int nsc = 0;
    for (int i = 0; i < g_dns_ns_count && i < ALW_DNS_NS_MAX; i++) {
        ns[nsc++] = g_dns_ns[i];
    }
    if (g_dns_ns_count == 0) {
        ns[nsc++] = "1.1.1.1";
        ns[nsc++] = "8.8.8.8";
    }

    for (int i = 0; i < nsc && *nv4 == 0; i++) {
        alw_dns_query_ns(node, 1, ns[i], v4, nv4, v6, nv6, ALW_AI_MAX_RECORDS);
    }
    if (*nv4 == 0 && g_dns_ns_count > 0) {
        /* Resolv.conf present but every entry failed: try public resolvers. */
        if (alw_dns_query_ns(node, 1, "1.1.1.1", v4, nv4, v6, nv6,
                             ALW_AI_MAX_RECORDS) <= 0) {
            alw_dns_query_ns(node, 1, "8.8.8.8", v4, nv4, v6, nv6,
                             ALW_AI_MAX_RECORDS);
        }
    }

    if (!want_v6 || *nv6 != 0) return;
    for (int i = 0; i < nsc && *nv6 == 0; i++) {
        alw_dns_query_ns(node, 28, ns[i], v4, nv4, v6, nv6, ALW_AI_MAX_RECORDS);
    }
    if (*nv6 == 0 && g_dns_ns_count > 0) {
        if (alw_dns_query_ns(node, 28, "1.1.1.1", v4, nv4, v6, nv6,
                             ALW_AI_MAX_RECORDS) <= 0) {
            alw_dns_query_ns(node, 28, "8.8.8.8", v4, nv4, v6, nv6,
                             ALW_AI_MAX_RECORDS);
        }
    }
}

/* Parse one /etc/hosts file for node and append matching addresses. */
static int alw_parse_hosts_file(const char *path, const char *node,
                                struct in_addr *v4, int *nv4,
                                struct in6_addr *v6, int *nv6,
                                int max_records) {
    int fd = (int)raw_syscall6(SYS_openat, AT_FDCWD, (long)path,
                               O_RDONLY | O_CLOEXEC, 0, 0, 0);
    if (fd < 0) return 0;
    char buf[4096];
    long n = raw_syscall6(SYS_read, fd, (long)buf, (long)sizeof(buf) - 1, 0, 0, 0);
    raw_syscall6(SYS_close, fd, 0, 0, 0, 0, 0);
    if (n <= 0) return 0;
    buf[n] = '\0';

    int found = 0;
    char *save = NULL;
    for (char *line = strtok_r(buf, "\n", &save); line;
         line = strtok_r(NULL, "\n", &save)) {
        char *hash = strchr(line, '#');
        if (hash) *hash = '\0';
        char *toks[32];
        int nt = 0;
        char *sv = NULL;
        for (char *t = strtok_r(line, " \t\r", &sv); t && nt < 32;
             t = strtok_r(NULL, " \t\r", &sv)) {
            toks[nt++] = t;
        }
        if (nt < 2) continue;
        struct in_addr a4;
        struct in6_addr a6;
        int is4 = inet_pton(AF_INET, toks[0], &a4) == 1;
        int is6 = !is4 && inet_pton(AF_INET6, toks[0], &a6) == 1;
        if (!is4 && !is6) continue;
        int match = 0;
        for (int i = 1; i < nt; i++) {
            if (strcasecmp(toks[i], node) == 0) {
                match = 1;
                break;
            }
        }
        if (!match) continue;
        if (is4 && *nv4 < max_records) {
            v4[*nv4] = a4;
            (*nv4)++;
            found++;
        } else if (is6 && *nv6 < max_records) {
            v6[*nv6] = a6;
            (*nv6)++;
            found++;
        }
    }
    return found;
}

static int alw_lookup_hosts(const char *node,
                            struct in_addr *v4, int *nv4,
                            struct in6_addr *v6, int *nv6) {
    *nv4 = 0;
    *nv6 = 0;
    int found = 0;
    char path[PATH_MAX];
    if (g_fakefs_root[0]) {
        snprintf(path, sizeof(path), "%s/etc/hosts", g_fakefs_root);
        found += alw_parse_hosts_file(path, node, v4, nv4, v6, nv6,
                                      ALW_AI_MAX_RECORDS);
    }
    if (g_profile_root[0]) {
        snprintf(path, sizeof(path), "%s/etc/hosts", g_profile_root);
        found += alw_parse_hosts_file(path, node, v4, nv4, v6, nv6,
                                      ALW_AI_MAX_RECORDS);
    }
    return found;
}

static int alw_resolve_service(const char *service, const struct addrinfo *hints,
                               uint16_t *port_out) {
    *port_out = 0;
    if (!service || !service[0]) return 0;
    char *end = NULL;
    long v = strtol(service, &end, 10);
    if (end && *end == '\0') {
        if (v < 0 || v > 65535) return -1;
        *port_out = htons((uint16_t)v);
        return 0;
    }
    int st = hints ? hints->ai_socktype : 0;
    int pr = hints ? hints->ai_protocol : 0;
    const char *proto = NULL;
    if (pr == IPPROTO_TCP || st == SOCK_STREAM) proto = "tcp";
    else if (pr == IPPROTO_UDP || st == SOCK_DGRAM) proto = "udp";
    struct servent *se = getservbyname(service, proto);
    if (!se && proto) se = getservbyname(service, NULL);
    if (!se) return -1;
    *port_out = (uint16_t)se->s_port;
    return 0;
}

static int alw_build_addrinfo(const char *node, uint16_t port,
                              const struct addrinfo *hints,
                              struct in_addr *v4, int nv4,
                              struct in6_addr *v6, int nv6,
                              int want_v4, int want_v6,
                              struct addrinfo **res) {
    int st0 = hints ? hints->ai_socktype : 0;
    int pr0 = hints ? hints->ai_protocol : 0;
    if (st0 == 0 && pr0 == IPPROTO_TCP) st0 = SOCK_STREAM;
    if (st0 == 0 && pr0 == IPPROTO_UDP) st0 = SOCK_DGRAM;

    int socktypes[2];
    int nst = 0;
    if (st0) {
        socktypes[nst++] = st0;
    } else {
        socktypes[nst++] = SOCK_STREAM;
        socktypes[nst++] = SOCK_DGRAM;
    }

    int add_canon = hints && (hints->ai_flags & AI_CANONNAME);
    struct addrinfo *head = NULL;
    struct addrinfo **tail = &head;

    for (int pass = 0; pass < 2; pass++) {
        int count = (pass == 0) ? (want_v4 ? nv4 : 0) : (want_v6 ? nv6 : 0);
        for (int i = 0; i < count; i++) {
            for (int s = 0; s < nst; s++) {
                int st = socktypes[s];
                int proto = pr0;
                if (proto == 0) {
                    if (st == SOCK_STREAM) proto = IPPROTO_TCP;
                    else if (st == SOCK_DGRAM) proto = IPPROTO_UDP;
                }
                const char *canon = (head == NULL && add_canon) ? node : NULL;
                struct addrinfo *ai;
                if (pass == 0) {
                    ai = alw_ai_new(AF_INET, st, proto, port, &v4[i], canon);
                } else {
                    ai = alw_ai_new(AF_INET6, st, proto, port, &v6[i], canon);
                }
                if (!ai) {
                    /* Free whatever we built so far. */
                    struct addrinfo *cur = head;
                    while (cur) {
                        struct addrinfo *next = cur->ai_next;
                        alw_ai_unregister_chain(cur);
                        alw_ai_alloc_t *a =
                            (alw_ai_alloc_t *)((char *)cur - offsetof(alw_ai_alloc_t, ai));
                        free(a);
                        cur = next;
                    }
                    return EAI_MEMORY;
                }
                *tail = ai;
                tail = &ai->ai_next;
            }
        }
    }

    *res = head;
    return head ? 0 : EAI_NONAME;
}

void freeaddrinfo(struct addrinfo *res) {
    if (!res) return;
    resolve_syms();
    if (alw_ai_unregister_chain(res)) {
        struct addrinfo *cur = res;
        while (cur) {
            struct addrinfo *next = cur->ai_next;
            alw_ai_alloc_t *a =
                (alw_ai_alloc_t *)((char *)cur - offsetof(alw_ai_alloc_t, ai));
            free(a);
            cur = next;
        }
        return;
    }
    if (real_freeaddrinfo) real_freeaddrinfo(res);
    else free(res);
}

int getaddrinfo(const char *node, const char *service,
                const struct addrinfo *hints, struct addrinfo **res) {
    resolve_syms();
    if (res) *res = NULL;
    if (!real_getaddrinfo) return EAI_SYSTEM;

    if (!node) return real_getaddrinfo(node, service, hints, res);
    if (hints && (hints->ai_flags & AI_NUMERICHOST))
        return real_getaddrinfo(node, service, hints, res);

    struct in_addr lit4;
    struct in6_addr lit6;
    if (inet_pton(AF_INET, node, &lit4) == 1 ||
        inet_pton(AF_INET6, node, &lit6) == 1) {
        return real_getaddrinfo(node, service, hints, res);
    }
    /* localhost is served by the Android hosts file, which glibc reads fine. */
    if (strcasecmp(node, "localhost") == 0 ||
        strcasecmp(node, "localhost.localdomain") == 0) {
        return real_getaddrinfo(node, service, hints, res);
    }

    int family = hints ? hints->ai_family : AF_UNSPEC;
    int want_v4 = (family == AF_UNSPEC || family == AF_INET);
    int want_v6 = (family == AF_UNSPEC || family == AF_INET6);
    if (!want_v4 && !want_v6)
        return real_getaddrinfo(node, service, hints, res);

    struct in_addr v4[ALW_AI_MAX_RECORDS];
    struct in6_addr v6[ALW_AI_MAX_RECORDS];
    int nv4 = 0, nv6 = 0;

    if (alw_lookup_hosts(node, v4, &nv4, v6, &nv6) <= 0) {
        alw_lookup_dns(node, want_v6, v4, &nv4, v6, &nv6);
    }

    int have4 = want_v4 && nv4 > 0;
    int have6 = want_v6 && nv6 > 0;
    if (!have4 && !have6)
        return real_getaddrinfo(node, service, hints, res);

    uint16_t port = 0;
    if (alw_resolve_service(service, hints, &port) != 0)
        return real_getaddrinfo(node, service, hints, res);

    int rc = alw_build_addrinfo(node, port, hints, v4, nv4, v6, nv6,
                                want_v4, want_v6, res);
    if (rc == EAI_MEMORY) return rc;
    if (rc != 0) return real_getaddrinfo(node, service, hints, res);
    return 0;
}

/* ============================================================================
 * gethostbyname*() hooks.
 *
 * getent(1) and some legacy callers resolve through gethostbyname2(), which
 * bypasses our getaddrinfo() override. Back it with the same hosts/DNS lookup
 * so those tools see the redirected nameservers too.
 * ============================================================================ */

/* Return 0 on success, -1 when no records exist, -2 when buf is too small. */
static int alw_fill_hostent(const char *name, int af,
                            struct in_addr *v4, int nv4,
                            struct in6_addr *v6, int nv6,
                            struct hostent *ret, char *buf, size_t buflen,
                            struct hostent **result) {
    int naddr = (af == AF_INET6) ? nv6 : nv4;
    if (naddr <= 0) return -1;
    size_t hlen = (af == AF_INET6) ? 16 : 4;
    size_t name_len = strlen(name) + 1;
    size_t al = sizeof(char *);
    size_t indirect = (sizeof(struct in6_addr) > al) ? sizeof(struct in6_addr) : al;
    size_t off = 0;

    if (off + name_len > buflen) return -2;
    char *namep = buf;
    memcpy(namep, name, name_len);
    off = name_len;

    off = (off + al - 1) & ~(al - 1);
    if (off + al > buflen) return -2;
    char **aliases = (char **)(buf + off);
    aliases[0] = NULL;
    off += al;

    size_t list_bytes = (size_t)(naddr + 1) * sizeof(char *);
    if (off + list_bytes > buflen) return -2;
    char **addr_list = (char **)(buf + off);
    off += list_bytes;

    off = (off + indirect - 1) & ~(indirect - 1);
    if (off + hlen * (size_t)naddr > buflen) return -2;
    for (int i = 0; i < naddr; i++) {
        char *dst = buf + off + hlen * (size_t)i;
        if (af == AF_INET6) memcpy(dst, &v6[i], 16);
        else memcpy(dst, &v4[i], 4);
        addr_list[i] = dst;
    }
    addr_list[naddr] = NULL;

    ret->h_name = namep;
    ret->h_aliases = aliases;
    ret->h_addrtype = af;
    ret->h_length = (int)hlen;
    ret->h_addr_list = addr_list;
    if (result) *result = ret;
    return 0;
}

int gethostbyname2_r(const char *name, int af, struct hostent *ret, char *buf,
                     size_t buflen, struct hostent **result, int *h_errnop) {
    resolve_syms();
    if (result) *result = NULL;
    if (!name || !ret || !buf || !result || (af != AF_INET && af != AF_INET6)) {
        if (h_errnop) *h_errnop = HOST_NOT_FOUND;
        return HOST_NOT_FOUND;
    }

    struct in_addr lit4;
    struct in6_addr lit6;
    if (af == AF_INET ? inet_pton(AF_INET, name, &lit4) == 1
                      : inet_pton(AF_INET6, name, &lit6) == 1) {
        if (real_gethostbyname2_r)
            return real_gethostbyname2_r(name, af, ret, buf, buflen, result,
                                         h_errnop);
        if (h_errnop) *h_errnop = HOST_NOT_FOUND;
        return HOST_NOT_FOUND;
    }
    if (strcasecmp(name, "localhost") == 0 ||
        strcasecmp(name, "localhost.localdomain") == 0) {
        if (real_gethostbyname2_r)
            return real_gethostbyname2_r(name, af, ret, buf, buflen, result,
                                         h_errnop);
        if (h_errnop) *h_errnop = HOST_NOT_FOUND;
        return HOST_NOT_FOUND;
    }

    struct in_addr v4[ALW_AI_MAX_RECORDS];
    struct in6_addr v6[ALW_AI_MAX_RECORDS];
    int nv4 = 0, nv6 = 0;
    if (alw_lookup_hosts(name, v4, &nv4, v6, &nv6) <= 0) {
        alw_lookup_dns(name, af == AF_INET6, v4, &nv4, v6, &nv6);
    }

    int rc = alw_fill_hostent(name, af, v4, nv4, v6, nv6, ret, buf, buflen,
                              result);
    if (rc == 0) {
        if (h_errnop) *h_errnop = NETDB_SUCCESS;
        return 0;
    }
    if (rc == -2) {
        if (h_errnop) *h_errnop = NETDB_INTERNAL;
        return ERANGE;
    }
    if (real_gethostbyname2_r)
        return real_gethostbyname2_r(name, af, ret, buf, buflen, result,
                                     h_errnop);
    if (h_errnop) *h_errnop = HOST_NOT_FOUND;
    return HOST_NOT_FOUND;
}

int gethostbyname_r(const char *name, struct hostent *ret, char *buf,
                    size_t buflen, struct hostent **result, int *h_errnop) {
    return gethostbyname2_r(name, AF_INET, ret, buf, buflen, result, h_errnop);
}

struct hostent *gethostbyname2(const char *name, int af) {
    static __thread struct hostent he;
    static __thread char hbuf[4096];
    struct hostent *res = NULL;
    int herr = 0;
    if (gethostbyname2_r(name, af, &he, hbuf, sizeof(hbuf), &res, &herr) != 0)
        return NULL;
    return res;
}

struct hostent *gethostbyname(const char *name) {
    return gethostbyname2(name, AF_INET);
}

/* ============================================================================
 * Sandbox Bypass (unshare, setns, prctl(PR_SET_SECCOMP)) + TASK-057 Phase 1
 * fake sandbox core: clone namespace masking, capset EPERM->success,
 * seccomp fake-success, setgroups/setfsuid/setfsgid fake_id0 parity
 * (matrix §5 clone row, §6 capset row, §12.4 rows 12/13)
 * ============================================================================ */

int unshare(int flags) {
    (void)flags;
    return 0;
}

int setns(int fd, int nstype) {
    (void)fd;
    (void)nstype;
    return 0;
}

int prctl(int option, ...) {
    resolve_syms();
    va_list ap;
    va_start(ap, option);
    unsigned long a2 = va_arg(ap, unsigned long);
    unsigned long a3 = va_arg(ap, unsigned long);
    unsigned long a4 = va_arg(ap, unsigned long);
    unsigned long a5 = va_arg(ap, unsigned long);
    va_end(ap);

    if (option == PR_SET_SECCOMP) {
        return 0;
    }
    return real_prctl(option, a2, a3, a4, a5);
}

/* TASK-057: clone() namespace-flag masking — mirrors the libnosandbox.c
 * unshare() semantics (RiceShimGenerator.kt): strip CLONE_NEW* before the
 * kernel sees them (the Android app domain cannot create namespaces;
 * unmasked clones die with SIGSYS/EPERM and take Chromium-class sandboxed
 * children down). Unlike unshare, a failed clone must NOT be faked as
 * success — clone() returning 0 means "I am the child", so faking it in the
 * parent would be catastrophic; other errors propagate honestly. glibc
 * exports clone as a weak alias of __clone (PLT-interposable, guest nm -D
 * verified); the child-side fn/arg trampoline lives in glibc, so without it
 * we cannot honour fn/arg — fail honestly instead. */
int clone(int (*fn)(void *), void *stack, int flags, void *arg, ...) {
    resolve_syms();
    va_list ap;
    va_start(ap, arg);
    void *ptid = va_arg(ap, void *);
    void *tls = va_arg(ap, void *);
    void *ctid = va_arg(ap, void *);
    va_end(ap);
    int masked = flags & ~ALW_CLONE_NEW_MASK;
    if (!real_clone) {
        errno = ENOSYS;
        return -1;
    }
    return real_clone(fn, stack, masked, arg, ptid, tls, ctid);
}

/* TASK-057: capset EPERM->success (fake_id0 parity, matrix §12.3): the app
 * domain holds no capabilities; capability-probing tools (systemd-adjacent,
 * fakeroot-class) would otherwise abort on EPERM. */
int capset(cap_user_header_t header, const cap_user_data_t data) {
    resolve_syms();
    int rc = real_capset ? real_capset(header, data)
                         : (int)raw_syscall6(SYS_capset, (long)header, (long)data,
                                             0, 0, 0, 0);
    if (rc == -1 && errno == EPERM) return 0;
    return rc;
}

/* TASK-057: seccomp(2) fake-success for the SET modes. Rationale: an
 * app-installed filter would SIGSYS under the Android app domain (masked to
 * -ENOSYS by the sigsys handler) and would collide with the Phase 2
 * SECCOMP_RET_TRAP plan (matrix §10 Phase 2 — one router-gated filter per
 * process). glibc exports no seccomp() wrapper (guest nm -D verified), so
 * this PLT hook future-proofs the symbol path; raw/syscall() callers are
 * covered by the syscall() dispatcher case in vfs_exec_syscall.c.
 * Informational ops (SECCOMP_GET_ACTION_AVAIL / SECCOMP_GET_NOTIF_SIZES)
 * pass through to the kernel. */
int seccomp(unsigned int operation, unsigned int flags, const void *args) {
    if (operation == SECCOMP_SET_MODE_STRICT ||
        operation == SECCOMP_SET_MODE_FILTER) {
        return 0;
    }
    return (int)raw_syscall6(SYS_seccomp, operation, flags, (long)args, 0, 0, 0);
}

/* TASK-049 audit: recvmsg interposer — logs SCM_RIGHTS fds arriving from
 * other processes (host-side buffer supply would show up here). Pure
 * pass-through when ALW_KGSL_TRACE is unset. */
ssize_t recvmsg(int sockfd, struct msghdr *msg, int flags) {
    static ssize_t (*real_recvmsg_fn)(int, struct msghdr *, int) = NULL;
    if (!real_recvmsg_fn) real_recvmsg_fn = dlsym(RTLD_NEXT, "recvmsg");
    ssize_t rc = real_recvmsg_fn
                   ? real_recvmsg_fn(sockfd, msg, flags)
                   : (ssize_t)raw_syscall6(SYS_recvmsg, sockfd, (long)msg, flags, 0, 0, 0);
    if (rc > 0 && alw_dev_trace_enabled() && msg && msg->msg_control &&
        msg->msg_controllen > 0 && msg->msg_controllen <= 4096) {
        for (struct cmsghdr *cm = CMSG_FIRSTHDR(msg); cm != NULL;
             cm = CMSG_NXTHDR((struct msghdr *)msg, cm)) {
            if (cm->cmsg_level == SOL_SOCKET && cm->cmsg_type == SCM_RIGHTS) {
                size_t nfd = (cm->cmsg_len - CMSG_LEN(0)) / sizeof(int);
                const int *fds = (const int *)CMSG_DATA(cm);
                for (size_t i = 0; i < nfd; i++) {
                    char fdinfo[256], buf[320];
                    alw_dev_fd_info(fds[i], fdinfo, sizeof(fdinfo));
                    int n = snprintf(buf, sizeof(buf),
                                     "recvmsg sockfd=%d fd[%zu]=%d [%s]\n",
                                     sockfd, i, fds[i], fdinfo);
                    alw_dev_trace_raw(buf, n);
                }
                break;
            }
        }
    }
    return rc;
}

ssize_t sendmsg(int sockfd, const struct msghdr *msg, int flags) {
    resolve_syms();
    if (!real_sendmsg) return raw_syscall6(SYS_sendmsg, sockfd, (long)msg, flags, 0, 0, 0);
    /* TASK-049 audit: log SCM_RIGHTS fds handed to other processes (the
     * Wayland bridge receives the guest's exported dma-buf fds this way). */
    if (alw_dev_trace_enabled() && msg && msg->msg_control &&
        msg->msg_controllen > 0 && msg->msg_controllen <= 4096) {
        for (struct cmsghdr *cm = CMSG_FIRSTHDR(msg); cm != NULL;
             cm = CMSG_NXTHDR((struct msghdr *)msg, cm)) {
            if (cm->cmsg_level == SOL_SOCKET && cm->cmsg_type == SCM_RIGHTS) {
                size_t nfd = (cm->cmsg_len - CMSG_LEN(0)) / sizeof(int);
                const int *fds = (const int *)CMSG_DATA(cm);
                for (size_t i = 0; i < nfd; i++) {
                    char fdinfo[256], buf[320];
                    alw_dev_fd_info(fds[i], fdinfo, sizeof(fdinfo));
                    int n = snprintf(buf, sizeof(buf),
                                     "sendmsg sockfd=%d fd[%zu]=%d [%s]\n",
                                     sockfd, i, fds[i], fdinfo);
                    alw_dev_trace_raw(buf, n);
                }
                break;
            }
        }
    }
    if (msg && msg->msg_control && msg->msg_controllen > 0 && msg->msg_controllen <= 4096) {
        int has_cred = 0;
        for (struct cmsghdr *cm = CMSG_FIRSTHDR(msg); cm != NULL; cm = CMSG_NXTHDR((struct msghdr *)msg, cm)) {
            if (cm->cmsg_level == SOL_SOCKET && cm->cmsg_type == SCM_CREDENTIALS &&
                cm->cmsg_len >= CMSG_LEN(sizeof(struct ucred))) {
                has_cred = 1;
                break;
            }
        }
        if (has_cred) {
            uint8_t ctrl_copy[4096];
            memcpy(ctrl_copy, msg->msg_control, msg->msg_controllen);
            struct msghdr copy = *msg;
            copy.msg_control = ctrl_copy;
            uid_t ruid = (uid_t)raw_syscall6(SYS_getuid, 0, 0, 0, 0, 0, 0);
            gid_t rgid = (gid_t)raw_syscall6(SYS_getgid, 0, 0, 0, 0, 0, 0);
            for (struct cmsghdr *cm = CMSG_FIRSTHDR(&copy); cm != NULL; cm = CMSG_NXTHDR(&copy, cm)) {
                if (cm->cmsg_level == SOL_SOCKET && cm->cmsg_type == SCM_CREDENTIALS &&
                    cm->cmsg_len >= CMSG_LEN(sizeof(struct ucred))) {
                    struct ucred *uc = (struct ucred *)CMSG_DATA(cm);
                    uc->uid = ruid;
                    uc->gid = rgid;
                }
            }
            return real_sendmsg(sockfd, &copy, flags);
        }
    }
    return real_sendmsg(sockfd, msg, flags);
}

/* Symmetric fake root for D-Bus EXTERNAL auth (TASK: kdenlive drawer launch).
 * getuid()/geteuid() report 0 below, so D-Bus clients announce EXTERNAL <uid 0>
 * while the kernel reports the real Android uid via SO_PEERCRED. dbus-daemon
 * compares both and rejects every client ("REJECTED EXTERNAL"), leaving libdbus
 * clients (QtDBus/KF6 → kdenlive, dolphin, ...) hanging with "Did not receive a
 * reply". Rewriting the returned ucred uid/gid to 0 (pid kept intact) makes
 * both sides of EXTERNAL auth agree across the whole LD_FAST session. */
int getsockopt(int sockfd, int level, int optname, void *optval, socklen_t *optlen) {
    resolve_syms();
    int rc;
    if (real_getsockopt) {
        rc = real_getsockopt(sockfd, level, optname, optval, optlen);
    } else {
        rc = (int)raw_syscall6(SYS_getsockopt, sockfd, level, optname,
                               (long)optval, (long)optlen, 0);
    }
    if (rc == 0 && level == SOL_SOCKET && optname == SO_PEERCRED &&
        optval != NULL && optlen != NULL && *optlen >= (socklen_t)sizeof(struct ucred)) {
        struct ucred *cr = (struct ucred *)optval;
        cr->uid = 0;
        cr->gid = 0;
    }
    return rc;
}

/* Fake root (UID/GID 0) so dbus-run-session, Hyprland, and pacman work without /etc/passwd Android UID */
uid_t getuid(void) { return 0; }
uid_t geteuid(void) { return 0; }
gid_t getgid(void) { return 0; }
gid_t getegid(void) { return 0; }
int getresuid(uid_t *ruid, uid_t *euid, uid_t *suid) {
    if (ruid) *ruid = 0;
    if (euid) *euid = 0;
    if (suid) *suid = 0;
    return 0;
}
int getresgid(gid_t *rgid, gid_t *egid, gid_t *sgid) {
    if (rgid) *rgid = 0;
    if (egid) *egid = 0;
    if (sgid) *sgid = 0;
    return 0;
}
int setuid(uid_t uid) { (void)uid; return 0; }
int seteuid(uid_t euid) { (void)euid; return 0; }
int setgid(gid_t gid) { (void)gid; return 0; }
int setegid(gid_t egid) { (void)egid; return 0; }
int setreuid(uid_t ruid, uid_t euid) { (void)ruid; (void)euid; return 0; }
int setregid(gid_t rgid, gid_t egid) { (void)rgid; (void)egid; return 0; }
int setresuid(uid_t ruid, uid_t euid, uid_t suid) { (void)ruid; (void)euid; (void)suid; return 0; }
int setresgid(gid_t rgid, gid_t egid, gid_t sgid) { (void)rgid; (void)egid; (void)sgid; return 0; }
/* TASK-057: complete the fake_id0 set* family (matrix §12.4 rows 12/13 —
 * PRoot fake_id0 overrides/emulates these; LD_FAST fakes success like the
 * setuid family above). Prototypes: <grp.h> setgroups, <sys/fsuid.h>
 * setfsuid/setfsgid (glibc declares both as int-returning). */
int setgroups(size_t size, const gid_t *list) { (void)size; (void)list; return 0; }
int setfsuid(uid_t uid) { (void)uid; return 0; }
int setfsgid(gid_t gid) { (void)gid; return 0; }

int getpwuid_r(uid_t uid, struct passwd *pwd, char *buf, size_t buflen, struct passwd **result) {
    resolve_syms();
    if (real_getpwuid_r) {
        int rc = real_getpwuid_r(uid, pwd, buf, buflen, result);
        if (rc == 0 && *result != NULL) return 0;
    }
    if (uid == 0 && pwd && buf && buflen >= 32) {
        char *p = buf;
        pwd->pw_name = p; memcpy(p, "root", 5); p += 5;
        pwd->pw_passwd = p; memcpy(p, "x", 2); p += 2;
        pwd->pw_uid = 0;
        pwd->pw_gid = 0;
        pwd->pw_gecos = p; memcpy(p, "root", 5); p += 5;
        pwd->pw_dir = p; memcpy(p, "/root", 6); p += 6;
        pwd->pw_shell = p; memcpy(p, "/bin/sh", 8);
        if (result) *result = pwd;
        return 0;
    }
    if (result) *result = NULL;
    return ENOENT;
}

struct passwd *getpwuid(uid_t uid) {
    static struct passwd pw;
    static char pw_buf[256];
    struct passwd *res = NULL;
    if (getpwuid_r(uid, &pw, pw_buf, sizeof(pw_buf), &res) == 0) return res;
    return NULL;
}

