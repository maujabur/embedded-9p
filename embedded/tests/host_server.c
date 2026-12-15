/* SPDX-License-Identifier: MIT */
/*
 * Host harness: the embedded connection engine and the board provider over
 * REAL TCP sockets (POSIX), so tools/smoke9p.sh can be validated against the
 * code that runs on the device, up to the socket layer. It is not lwIP and not
 * a Linux mount test. Usage: host_server [port]   (0 = ephemeral; prints
 * "listening PORT" on stdout). Stops on SIGTERM/SIGINT.
 */
#define _GNU_SOURCE
#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#include "board/e9p_board.h"
#include "net/e9p_net.h"

static volatile sig_atomic_t stop;
static int lfd = -1;
static e9p_net net;
static e9p_session sess;
static e9p_fid fids[64];
static uint8_t rx[4096], tx[4096];
static e9p_board board;
static e9p_board_sim sim;

static uint64_t now_ms(void *u)
{
    struct timespec ts;
    (void)u;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u;
}
static uint64_t sim_now(void *u) { return now_ms(u); }

static long cls(int e, int *native)
{
    *native = e;
    return e == EAGAIN || e == EWOULDBLOCK ? E9P_NET_AGAIN
         : e == EINTR ? E9P_NET_INTR : E9P_NET_FAIL;
}
static int op_accept(void *u, int *fd, e9p_net_peer *p, int *native)
{
    struct sockaddr_in a;
    socklen_t l = sizeof a;
    int c = accept4(lfd, (struct sockaddr *)&a, &l, SOCK_NONBLOCK);
    (void)u;
    if (c < 0) {
        if (errno == EAGAIN || errno == EWOULDBLOCK)
            return 0;
        *native = errno;
        return -1;
    }
    *fd = c;
    memset(p, 0, sizeof *p);
    memcpy(p->addr, &a.sin_addr, 4);
    p->port = ntohs(a.sin_port);
    return 1;
}
static long op_recv(void *u, int fd, void *b, size_t n, int *native)
{
    ssize_t r = recv(fd, b, n, 0);
    (void)u;
    return r >= 0 ? (long)r : cls(errno, native);
}
static long op_send(void *u, int fd, const void *b, size_t n, int *native)
{
    ssize_t r = send(fd, b, n, MSG_NOSIGNAL);
    (void)u;
    return r > 0 ? (long)r : r == 0 ? E9P_NET_AGAIN : cls(errno, native);
}
static int op_alive(void *u, int fd)
{
    char c;
    ssize_t r = recv(fd, &c, 1, MSG_PEEK | MSG_DONTWAIT);
    (void)u;
    return !(r == 0 || (r < 0 && errno != EAGAIN && errno != EWOULDBLOCK &&
                        errno != EINTR));
}
static int mapopt(e9p_net_opt o, int *lv, int *nm)
{
    switch (o) {
    case E9P_NET_OPT_NODELAY: *lv = IPPROTO_TCP; *nm = TCP_NODELAY; return 0;
    case E9P_NET_OPT_KEEPALIVE: *lv = SOL_SOCKET; *nm = SO_KEEPALIVE; return 0;
    case E9P_NET_OPT_KEEPIDLE: *lv = IPPROTO_TCP; *nm = TCP_KEEPIDLE; return 0;
    case E9P_NET_OPT_KEEPINTVL: *lv = IPPROTO_TCP; *nm = TCP_KEEPINTVL; return 0;
    case E9P_NET_OPT_KEEPCNT: *lv = IPPROTO_TCP; *nm = TCP_KEEPCNT; return 0;
    default: return -1;
    }
}
static int op_set(void *u, int fd, e9p_net_opt o, int v, int *native)
{
    int lv, nm;
    (void)u;
    if (mapopt(o, &lv, &nm))
        return E9P_NET_NOTSUP;
    if (setsockopt(fd, lv, nm, &v, sizeof v) == 0)
        return 0;
    *native = errno;
    return E9P_NET_FAIL;
}
static int op_get(void *u, int fd, e9p_net_opt o, int *v)
{
    int lv, nm, x = 0;
    socklen_t l = sizeof x;
    (void)u;
    if (mapopt(o, &lv, &nm) || getsockopt(fd, lv, nm, &x, &l))
        return E9P_NET_FAIL;
    *v = x;
    return 0;
}
static void op_close(void *u, int fd) { (void)u; close(fd); }
static void op_log(void *u, const char *fmt, va_list ap)
{
    (void)u;
    vfprintf(stderr, fmt, ap);
    fputc('\n', stderr);
}
static void on_sig(int s) { (void)s; stop = 1; }

int main(int argc, char **argv)
{
    struct sockaddr_in a;
    socklen_t al = sizeof a;
    e9p_net_config c;
    e9p_net_mem m;
    e9p_board_info info;
    e9p_board_port bp;
    int one = 1;
    unsigned port = argc > 1 ? (unsigned)atoi(argv[1]) : 0;

    memset(&c, 0, sizeof c);
    memset(&sim, 0, sizeof sim);
    sim.now_ms = sim_now;
    bp = e9p_board_sim_port(&sim);
    info.fw_version = "host-harness";
    info.sdk_version = "POSIX";
    info.msize = 4096;
    info.max_fids = 64;
    if (e9p_board_init(&board, &bp, &info) != 0)
        return 1;
    c.provider = &e9p_board_provider;
    c.provider_ctx = &board;
    c.msize_max = 4096;
    c.max_fids = 64;
    c.max_waiting = 1;
    c.grace_ms = 3000;
    c.frame_timeout_ms = 5000;
    c.setup_timeout_ms = 10000;
    c.send_timeout_ms = 10000;
    c.keepalive_idle_s = 30;
    c.keepalive_intvl_s = 5;
    c.keepalive_cnt = 3;
    c.ops.now_ms = now_ms;
    c.ops.accept = op_accept;
    c.ops.recv = op_recv;
    c.ops.send = op_send;
    c.ops.peer_alive = op_alive;
    c.ops.setopt = op_set;
    c.ops.getopt = op_get;
    c.ops.close = op_close;
    c.ops.log = op_log;
    m.sess = &sess; m.fids = fids; m.rx = rx; m.tx = tx;
    if (e9p_net_init(&net, &c, &m) != 0)
        return 1;

    lfd = socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK, 0);
    setsockopt(lfd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK); /* the harness is loopback only */
    a.sin_port = htons((uint16_t)port);
    if (bind(lfd, (struct sockaddr *)&a, sizeof a) || listen(lfd, 4) ||
        getsockname(lfd, (struct sockaddr *)&a, &al))
        return 1;
    signal(SIGTERM, on_sig);
    signal(SIGINT, on_sig);
    printf("listening %u\n", (unsigned)ntohs(a.sin_port));
    fflush(stdout);

    while (!stop) {
        e9p_net_wait w;
        struct pollfd p[2];
        unsigned n = 0;
        e9p_net_step(&net);
        e9p_board_poll(&board);
        e9p_net_wait_info(&net, &w);
        p[n].fd = w.listener_paused ? -1 : lfd; p[n].events = POLLIN; n++;
        if (w.conn_fd >= 0) {
            p[n].fd = w.conn_fd;
            p[n].events = w.conn_want_write ? POLLOUT : POLLIN;
            n++;
        }
        poll(p, n, w.timer_armed ? (int)E9P_NET_TICK_MS : 250);
    }
    e9p_net_shutdown(&net);
    close(lfd);
    return 0;
}
