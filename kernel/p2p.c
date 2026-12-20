/*
 * Shield OS - sockets for torrent: plain TCP and UDP, direct, never through Tor, without blocking.
 *
 * Only for what security_p2p_check allows (network switch, permission "net", firewall "p2p no"). A program gets
 * handles of its own; what it leaves open is closed when it ends. The bytes count in the network usage of
 * its package, like the other connections.
 */
#include "kinternal.h"
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <poll.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#define MAX_P2P 256
#define P2P_PER_PROC 120

static struct {
    int used, pid, fd, udp;
    long long bytes;
    char pkg[64];
} socks[MAX_P2P];
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t first_lock = PTHREAD_MUTEX_INITIALIZER;
static int logged_pid;

static void sock_free(int i) {
    close(socks[i].fd);
    net_count(socks[i].pkg, socks[i].bytes);
    socks[i].used = 0;
}

/* a slot for a new socket of this process, or -EMFILE */
static int slot_for(int fd, int udp) {
    kproc_t *p = proc_self();
    int i, slot = -1, mine = 0;
    pthread_mutex_lock(&lock);
    for (i = 0; i < MAX_P2P; i++) {
        if (socks[i].used && !proc_exists(socks[i].pid)) sock_free(i);
        if (socks[i].used && socks[i].pid == p->pid) mine++;
        if (!socks[i].used && slot < 0) slot = i;
    }
    if (slot >= 0 && mine < P2P_PER_PROC) {
        socks[slot].used = 1;
        socks[slot].pid = p->pid;
        socks[slot].fd = fd;
        socks[slot].udp = udp;
        socks[slot].bytes = 0;
        snprintf(socks[slot].pkg, sizeof socks[slot].pkg, "%s", p->pkg);
    } else {
        slot = -EMFILE;
    }
    pthread_mutex_unlock(&lock);
    if (slot < 0) close(fd);
    return slot;
}

static int fd_of(int h, int *udp) {
    int fd = -EBADF;
    if (h < 0 || h >= MAX_P2P) return -EBADF;
    pthread_mutex_lock(&lock);
    if (socks[h].used && socks[h].pid == proc_self()->pid) {
        fd = socks[h].fd;
        if (udp) *udp = socks[h].udp;
    }
    pthread_mutex_unlock(&lock);
    return fd;
}

static void count(int h, long long n) {
    if (n <= 0) return;
    pthread_mutex_lock(&lock);
    if (socks[h].used) socks[h].bytes += n;
    pthread_mutex_unlock(&lock);
}

/* the audit log says once for each program that it used torrent, not once for each peer */
static void log_first(void) {
    int pid = proc_self()->pid, first;
    pthread_mutex_lock(&first_lock);
    first = logged_pid != pid;
    logged_pid = pid;
    pthread_mutex_unlock(&first_lock);
    if (first) audit_log("net.allow", "p2p mode=direct");
}

static int is_ipv4(const char *host) {
    struct in_addr a;
    return inet_pton(AF_INET, host, &a) == 1;
}

/* host (IPv4 or name, checked) and port to an address; only IPv4 */
static int resolve(const char *host, int port, struct sockaddr_in *sa, int check) {
    struct addrinfo hints, *res = NULL;
    int r;
    if (!host || port <= 0 || port > 65535) return -EINVAL;
    if (check && (r = security_p2p_check(host)) < 0) return r;
    memset(sa, 0, sizeof *sa);
    sa->sin_family = AF_INET;
    sa->sin_port = htons((uint16_t)port);
    if (inet_pton(AF_INET, host, &sa->sin_addr) == 1) return 0;
    memset(&hints, 0, sizeof hints);
    hints.ai_family = AF_INET;
    if (getaddrinfo(host, NULL, &hints, &res) != 0 || !res) return -ENOENT;
    sa->sin_addr = ((struct sockaddr_in *)res->ai_addr)->sin_addr;
    freeaddrinfo(res);
    return 0;
}

static int nonblocking(int fd) {
    int fl = fcntl(fd, F_GETFL);
    return fl < 0 ? -errno : fcntl(fd, F_SETFL, fl | O_NONBLOCK) < 0 ? -errno : 0;
}

int sys_p2p_tcp(const char *host, int port) {
    struct sockaddr_in sa;
    int fd, r = resolve(host, port, &sa, 1);
    if (r < 0) return r;
    if (sa.sin_addr.s_addr == htonl(INADDR_ANY)) return -EINVAL;
    fd = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) return -errno;
    if ((r = nonblocking(fd)) < 0) {
        close(fd);
        return r;
    }
    if (connect(fd, (struct sockaddr *)&sa, sizeof sa) < 0 && errno != EINPROGRESS) {
        r = -errno;
        close(fd);
        return r;
    }
    log_first();
    return slot_for(fd, 0);
}

int sys_p2p_udp(void) {
    struct sockaddr_in sa;
    int fd, r = security_p2p_check("0.0.0.0");
    if (r < 0) return r;
    fd = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    if (fd < 0) return -errno;
    memset(&sa, 0, sizeof sa);
    sa.sin_family = AF_INET;
    if (nonblocking(fd) < 0 || bind(fd, (struct sockaddr *)&sa, sizeof sa) < 0) {
        r = -errno;
        close(fd);
        return r ? r : -EIO;
    }
    log_first();
    return slot_for(fd, 1);
}

int sys_p2p_listen(int port) {
    struct sockaddr_in sa;
    int fd, one = 1, r;
    if (port < 0 || port > 65535) return -EINVAL;
    if ((r = security_p2p_check("0.0.0.0")) < 0) return r;
    fd = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) return -errno;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    memset(&sa, 0, sizeof sa);
    sa.sin_family = AF_INET;
    sa.sin_port = htons((uint16_t)port);
    if (nonblocking(fd) < 0 || bind(fd, (struct sockaddr *)&sa, sizeof sa) < 0 || listen(fd, 16) < 0) {
        r = -errno;
        close(fd);
        return r ? r : -EIO;
    }
    log_first();
    return slot_for(fd, 0);
}

static void name_of(const struct sockaddr_in *sa, char *from, size_t n) {
    char ip[INET_ADDRSTRLEN] = "";
    if (!from || !n) return;
    inet_ntop(AF_INET, &sa->sin_addr, ip, sizeof ip);
    snprintf(from, n, "%s:%u", ip, (unsigned)ntohs(sa->sin_port));
}

int sys_p2p_accept(int h, char *from, size_t n) {
    struct sockaddr_in sa;
    socklen_t sl = sizeof sa;
    int fd = fd_of(h, NULL), c;
    if (fd < 0) return fd;
    c = accept(fd, (struct sockaddr *)&sa, &sl);
    if (c < 0) return errno == EWOULDBLOCK ? -EAGAIN : -errno;
    fcntl(c, F_SETFD, FD_CLOEXEC);
    if (nonblocking(c) < 0) {
        close(c);
        return -EIO;
    }
    name_of(&sa, from, n);
    return slot_for(c, 0);
}

int sys_p2p_send(int h, const void *buf, size_t n, const char *host, int port) {
    int udp = 0, fd = fd_of(h, &udp);
    ssize_t r;
    if (fd < 0) return fd;
    if (!buf) return -EINVAL;
    if (n > (1 << 20)) n = 1 << 20;
    if (udp) {
        struct sockaddr_in sa;
        /* names (trackers, the first nodes of the DHT) are checked; addresses given by the peers go as they are */
        int e = resolve(host, port, &sa, host && !is_ipv4(host));
        if (e < 0) return e;
        r = sendto(fd, buf, n, MSG_NOSIGNAL, (struct sockaddr *)&sa, sizeof sa);
    } else {
        r = send(fd, buf, n, MSG_NOSIGNAL);
    }
    if (r < 0) return errno == EWOULDBLOCK || errno == ENOTCONN ? -EAGAIN : -errno;
    count(h, r);
    return (int)r;
}

int sys_p2p_recv(int h, void *buf, size_t n, char *from, size_t fn) {
    struct sockaddr_in sa;
    socklen_t sl = sizeof sa;
    int udp = 0, fd = fd_of(h, &udp);
    ssize_t r;
    if (fd < 0) return fd;
    if (!buf) return -EINVAL;
    if (n > (1 << 20)) n = 1 << 20;
    r = udp ? recvfrom(fd, buf, n, 0, (struct sockaddr *)&sa, &sl) : recv(fd, buf, n, 0);
    if (r < 0) return errno == EWOULDBLOCK ? -EAGAIN : -errno;
    if (udp) name_of(&sa, from, fn);
    count(h, r);
    return (int)r;
}

int sys_p2p_wait(const int *hs, const int *want, int *got, int count_, int timeout_ms) {
    kproc_t *p = proc_self();
    struct pollfd pf[MAX_P2P];
    int i, waited = 0, n = 0;
    if (count_ < 0 || count_ > MAX_P2P || (count_ && (!hs || !want || !got))) return -EINVAL;
    for (i = 0; i < count_; i++) {
        int fd = fd_of(hs[i], NULL);
        pf[i].fd = fd < 0 ? -1 : fd;
        pf[i].events = (short)((want[i] & 1 ? POLLIN : 0) | (want[i] & 2 ? POLLOUT : 0));
        pf[i].revents = 0;
        got[i] = fd < 0 ? 4 : 0;
        if (fd < 0) n++;
    }
    if (n) return n;
    /* in slices, so a program that is killed does not stay stuck */
    for (;;) {
        int slice = timeout_ms < 0 ? 250 : (timeout_ms - waited < 250 ? timeout_ms - waited : 250);
        int r = poll(pf, (nfds_t)count_, slice > 0 ? slice : 0);
        if (r < 0 && errno != EINTR) return -errno;
        if (r > 0) break;
        if (p->killed || p->pending) return -EINTR;
        waited += slice;
        if (timeout_ms >= 0 && waited >= timeout_ms) return 0;
    }
    for (i = 0; i < count_; i++) {
        short e = pf[i].revents;
        got[i] = (e & (POLLIN | POLLHUP) ? 1 : 0) | (e & POLLOUT ? 2 : 0) | (e & (POLLERR | POLLNVAL) ? 4 : 0);
        if (got[i]) n++;
    }
    return n;
}

int sys_p2p_port(int h) {
    struct sockaddr_in sa;
    socklen_t sl = sizeof sa;
    int fd = fd_of(h, NULL);
    if (fd < 0) return fd;
    if (getsockname(fd, (struct sockaddr *)&sa, &sl) < 0) return -errno;
    return ntohs(sa.sin_port);
}

/* a TCP socket whose connection failed: the reason, or 0 while it is fine */
int sys_p2p_error(int h) {
    int fd = fd_of(h, NULL), e = 0;
    socklen_t l = sizeof e;
    if (fd < 0) return fd;
    if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &e, &l) < 0) return -errno;
    return -e;
}

int sys_p2p_close(int h) {
    int r = -EBADF;
    if (h < 0 || h >= MAX_P2P) return -EBADF;
    pthread_mutex_lock(&lock);
    if (socks[h].used && socks[h].pid == proc_self()->pid) {
        sock_free(h);
        r = 0;
    }
    pthread_mutex_unlock(&lock);
    return r;
}
