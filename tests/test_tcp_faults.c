/* SPDX-License-Identifier: MIT */
/*
 * Deterministic fault injection for the POSIX transport (audit C01, C04).
 *
 * e9p_tcp.c is compiled a second time with -DE9P_TCP_TEST_HOOKS, which routes
 * calloc/malloc/free/setsockopt/close through the functions defined here.
 * The tests then make the Nth allocation fail, make a chosen socket option
 * fail, and record every close() so that closing a descriptor the server does
 * not own is a test failure.
 *
 * Not a Linux mount test and not a statement about lwIP.
 */
#define _GNU_SOURCE
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <stdio.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "e9p_tcp_hooks.h"
#include "synth.h"

static int failures, checks;
#define CHECK(c)                                                              \
    do {                                                                      \
        checks++;                                                             \
        if (!(c)) {                                                           \
            failures++;                                                       \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c);      \
        }                                                                     \
    } while (0)

/* ---- hooks ------------------------------------------------------------ */

static unsigned g_allocs;       /* allocation attempts so far              */
static unsigned g_fail_at;      /* 1-based attempt that fails; 0 = none     */
static long g_live;             /* allocations not yet freed                */
static int g_closed[64];        /* every fd passed to close(), in order     */
static unsigned g_nclosed;
static int g_fail_opt_level = -1, g_fail_opt_name = -1; /* setsockopt fault */
static int g_fail_all_opts;     /* fail every setsockopt                    */
static unsigned g_opt_calls;

static int alloc_fails(void)
{
    g_allocs++;
    return g_fail_at && g_allocs == g_fail_at;
}

void *e9p_hk_calloc(size_t n, size_t sz)
{
    void *p;
    if (alloc_fails()) {
        errno = ENOMEM;
        return NULL;
    }
    p = calloc(n, sz);
    if (p)
        g_live++;
    return p;
}

void *e9p_hk_malloc(size_t sz)
{
    void *p;
    if (alloc_fails()) {
        errno = ENOMEM;
        return NULL;
    }
    p = malloc(sz);
    if (p)
        g_live++;
    return p;
}

void e9p_hk_free(void *p)
{
    if (p) {
        g_live--;
        free(p);
    }
}

int e9p_hk_setsockopt(int fd, int level, int name, const void *val,
                      socklen_t len)
{
    g_opt_calls++;
    if (g_fail_all_opts || (level == g_fail_opt_level && name == g_fail_opt_name)) {
        errno = ENOPROTOOPT;
        return -1;
    }
    return setsockopt(fd, level, name, val, len);
}

int e9p_hk_close(int fd)
{
    if (g_nclosed < sizeof g_closed / sizeof g_closed[0])
        g_closed[g_nclosed] = fd;
    g_nclosed++;
    return close(fd);
}

/* ---- controllable clock and I/O ---------------------------------------- */

static int g_fake;              /* 1: the transport sees g_clock, not the OS */
static uint64_t g_clock;
static uint64_t g_poll_advance; /* added to g_clock after every poll()       */
static int g_accept_errno;      /* !=0: accept4 fails with it (not consumed) */
static unsigned g_accept_calls;
static unsigned g_recv_ok, g_recv_adv_on; /* advance after the Nth good recv */
static uint64_t g_recv_adv;
static int g_send_eagain;       /* next N send() calls fail with EAGAIN      */
static uint64_t g_clunk_adv, g_read_adv; /* provider callbacks that take time */

uint64_t e9p_hk_now_ms(void)
{
    struct timespec ts;
    if (g_fake)
        return g_clock;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u;
}

int e9p_hk_poll(struct pollfd *fds, nfds_t n, int timeout_ms)
{
    int rc = poll(fds, n, g_fake ? 0 : timeout_ms);
    if (g_fake)
        g_clock += g_poll_advance;
    return rc;
}

int e9p_hk_accept4(int fd, struct sockaddr *a, socklen_t *l, int flags)
{
    g_accept_calls++;
    if (g_accept_errno) {
        errno = g_accept_errno;
        return -1;
    }
    return accept4(fd, a, l, flags);
}

ssize_t e9p_hk_recv(int fd, void *buf, size_t n, int flags)
{
    ssize_t k = recv(fd, buf, n, flags);
    if (k > 0 && !(flags & MSG_PEEK) && g_recv_adv_on && ++g_recv_ok == g_recv_adv_on)
        g_clock += g_recv_adv;
    return k;
}

ssize_t e9p_hk_send(int fd, const void *buf, size_t n, int flags)
{
    if (g_send_eagain > 0) {
        g_send_eagain--;
        errno = EAGAIN;
        return -1;
    }
    return send(fd, buf, n, flags);
}

static void reset_hooks(void)
{
    g_fake = 0;
    g_clock = 0;
    g_poll_advance = 0;
    g_accept_errno = 0;
    g_accept_calls = 0;
    g_recv_ok = g_recv_adv_on = 0;
    g_recv_adv = 0;
    g_send_eagain = 0;
    g_clunk_adv = g_read_adv = 0;
    g_allocs = 0;
    g_fail_at = 0;
    g_live = 0;
    g_nclosed = 0;
    g_fail_opt_level = g_fail_opt_name = -1;
    g_fail_all_opts = 0;
    g_opt_calls = 0;
}

static int closed_fd(int fd)
{
    unsigned i;
    for (i = 0; i < g_nclosed && i < sizeof g_closed / sizeof g_closed[0]; i++)
        if (g_closed[i] == fd)
            return 1;
    return 0;
}

/* ---- fd 0 as an innocent bystander ------------------------------------ */

static int saved_fd0 = -2;
static dev_t fd0_dev;
static ino_t fd0_ino;

/* Make descriptor 0 a known pipe end that the server never owns. Works when
 * stdin was closed at start (pipe() then returns 0 and 1): the pipe ends are
 * first moved out of the way, and every step is checked. */
static void fd0_guard_open(void)
{
    int p[2], r, w;
    struct stat st;
    saved_fd0 = dup(0); /* -1 if 0 was closed */
    if (pipe(p) != 0) {
        perror("pipe");
        exit(2);
    }
    r = fcntl(p[0], F_DUPFD, 10);
    w = fcntl(p[1], F_DUPFD, 10);
    if (r < 0 || w < 0)
        exit(2);
    close(p[0]);
    close(p[1]);
    if (dup2(r, 0) != 0) {
        perror("dup2");
        exit(2);
    }
    close(r);
    close(w);
    if (fstat(0, &st) != 0) {
        perror("fstat");
        exit(2);
    }
    fd0_dev = st.st_dev;
    fd0_ino = st.st_ino;
}

static int fd0_intact(void)
{
    struct stat st;
    return fcntl(0, F_GETFD) != -1 && fstat(0, &st) == 0 &&
           st.st_dev == fd0_dev && st.st_ino == fd0_ino;
}

static void fd0_guard_close(void)
{
    if (saved_fd0 >= 0) {
        dup2(saved_fd0, 0);
        close(saved_fd0);
    } else {
        close(0);
    }
}

/* Number of descriptors this process has open (Linux). */
static int open_fds(void)
{
    int n = 0, fd;
    long lim = sysconf(_SC_OPEN_MAX);
    if (lim < 0 || lim > 4096)
        lim = 4096;
    for (fd = 0; fd < lim; fd++)
        if (fcntl(fd, F_GETFD) != -1)
            n++;
    return n;
}

/* ---- minimal client ---------------------------------------------------- */

static void put32(uint8_t *b, uint32_t v)
{
    b[0] = (uint8_t)v;
    b[1] = (uint8_t)(v >> 8);
    b[2] = (uint8_t)(v >> 16);
    b[3] = (uint8_t)(v >> 24);
}

static int dial(e9p_tcp_server *srv)
{
    struct sockaddr_in a;
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET;
    a.sin_port = htons(e9p_tcp_port(srv));
    inet_pton(AF_INET, "127.0.0.1", &a.sin_addr);
    if (connect(fd, (struct sockaddr *)&a, sizeof a) < 0) {
        perror("connect");
        exit(2);
    }
    return fd;
}

static void pump(e9p_tcp_server *srv, int rounds)
{
    int i;
    for (i = 0; i < rounds; i++)
        e9p_tcp_run_once(srv, 1);
}

/* Tversion; 1 if Rversion arrived, 0 if the server closed, -1 on timeout. */
static int try_version(e9p_tcp_server *srv, int fd)
{
    uint8_t f[32], r[64];
    size_t n = 0;
    int i;
    f[4] = 100;
    f[5] = 0xff;
    f[6] = 0xff;
    put32(f + 7, 8192);
    f[11] = 6;
    f[12] = 0;
    memcpy(f + 13, "9P2000", 6);
    n = 19;
    put32(f, (uint32_t)n);
    send(fd, f, n, MSG_NOSIGNAL);
    for (i = 0; i < 500; i++) {
        struct pollfd p = {fd, POLLIN, 0};
        ssize_t k;
        e9p_tcp_run_once(srv, 0);
        if (poll(&p, 1, 1) <= 0)
            continue;
        k = recv(fd, r, sizeof r, 0);
        if (k == 0 || (k < 0 && errno != EAGAIN))
            return 0;
        if (k > 4 && r[4] == 101)
            return 1;
    }
    return -1;
}

/* ---- configuration helpers --------------------------------------------- */

static synth sy;

static void cfg_base(e9p_tcp_config *c)
{
    e9p_tcp_config_default(c);
    c->port = 0;
    c->provider = &synth_provider;
    c->provider_ctx = &sy;
    c->max_conns = 3;
    c->max_waiting = 2;
    c->max_fids = 8;
    c->msize_max = 4096;
}

/* ---- C01: partial allocation failure ------------------------------------ */

static void test_alloc_failure_sweep(void)
{
    e9p_tcp_config cfg;
    e9p_tcp_server *srv;
    unsigned total, k;
    int err, fds_before;

    synth_init(&sy);
    cfg_base(&cfg);

    /* Count the allocations of a successful create. */
    reset_hooks();
    srv = e9p_tcp_create(&cfg, &err);
    CHECK(srv != NULL && err == 0);
    total = g_allocs;
    CHECK(total == 1u + 3u + 4u * cfg.max_conns); /* srv, c, w, pfd, 4/conn */
    e9p_tcp_destroy(srv);
    CHECK(g_live == 0);
    CHECK(g_nclosed == 1); /* exactly the listening socket */

    fd0_guard_open();
    fds_before = open_fds();
    /* Fail each allocation in turn. */
    for (k = 1; k <= total; k++) {
        reset_hooks();
        g_fail_at = k;
        srv = e9p_tcp_create(&cfg, &err);
        CHECK(srv == NULL);
        CHECK(err == ENOMEM);
        CHECK(g_live == 0);        /* nothing leaked */
        CHECK(g_nclosed == 0);     /* no descriptor was closed at all ... */
        CHECK(!closed_fd(0));      /* ... above all, not descriptor 0 */
        CHECK(fd0_intact());
        CHECK(open_fds() == fds_before);
    }
    /* With the 1-conn profile too (smallest table). */
    cfg.max_conns = 1;
    cfg.max_waiting = 0;
    reset_hooks();
    srv = e9p_tcp_create(&cfg, &err);
    CHECK(srv != NULL);
    total = g_allocs;
    e9p_tcp_destroy(srv);
    for (k = 1; k <= total; k++) {
        reset_hooks();
        g_fail_at = k;
        srv = e9p_tcp_create(&cfg, &err);
        CHECK(srv == NULL && err == ENOMEM && g_live == 0);
        CHECK(g_nclosed == 0 && fd0_intact());
    }
    CHECK(fd0_intact());
    fd0_guard_close();
}

/* Failures after the allocations (bind, bad address) release everything and
 * close only the descriptors the server created. */
static void test_create_failure_after_allocation(void)
{
    e9p_tcp_config cfg;
    e9p_tcp_server *srv, *first;
    int err, fds_before;

    synth_init(&sy);
    cfg_base(&cfg);
    fd0_guard_open();
    fds_before = open_fds();

    reset_hooks();
    first = e9p_tcp_create(&cfg, &err); /* holds a port */
    CHECK(first != NULL);
    cfg.port = e9p_tcp_port(first);
    reset_hooks();
    srv = e9p_tcp_create(&cfg, &err);
    CHECK(srv == NULL && err == EADDRINUSE);
    CHECK(g_live == 0);
    CHECK(g_nclosed == 1 && !closed_fd(0)); /* only its own socket */
    CHECK(fd0_intact());
    e9p_tcp_destroy(first);

    cfg.port = 0;
    cfg.bind_addr = "not an address";
    reset_hooks();
    srv = e9p_tcp_create(&cfg, &err);
    CHECK(srv == NULL && err == EINVAL && g_live == 0 && g_nclosed == 0);

    cfg.bind_addr = "127.0.0.1";
    cfg.max_fids = 0;      /* rejected before anything is allocated */
    reset_hooks();
    CHECK(e9p_tcp_create(&cfg, &err) == NULL && err == EINVAL);
    CHECK(g_allocs == 0 && g_live == 0);
    cfg.max_fids = 8;
    cfg.keepalive_idle_s = 0x80000000u; /* would become negative as int */
    reset_hooks();
    CHECK(e9p_tcp_create(&cfg, &err) == NULL && err == EINVAL);
    CHECK(g_allocs == 0);
    CHECK(open_fds() == fds_before && fd0_intact());
    fd0_guard_close();
}

/* A server with live connections closes exactly its own descriptors and
 * keeps its counters consistent across create/serve/destroy cycles. */
static void test_close_accounting(void)
{
    e9p_tcp_config cfg;
    e9p_tcp_server *srv;
    e9p_tcp_stats st;
    int err, a, b, i, fds_before;

    synth_init(&sy);
    cfg_base(&cfg);
    fd0_guard_open();
    fds_before = open_fds();
    for (i = 0; i < 3; i++) {
        reset_hooks();
        srv = e9p_tcp_create(&cfg, &err);
        CHECK(srv != NULL);
        a = dial(srv);
        b = dial(srv);
        CHECK(try_version(srv, a) == 1);
        CHECK(try_version(srv, b) == 1);
        e9p_tcp_stats_get(srv, &st);
        CHECK(st.active == 2 && st.accepted == 2);
        close(a);
        pump(srv, 30);
        e9p_tcp_stats_get(srv, &st);
        CHECK(st.active == 1 && st.closed == 1);
        e9p_tcp_destroy(srv); /* closes b's server side and the listener */
        close(b);
        CHECK(g_live == 0);
        CHECK(g_nclosed == 3); /* conn a, conn b, listener: nothing else */
        CHECK(!closed_fd(0) && fd0_intact());
        CHECK(open_fds() == fds_before);
    }
    fd0_guard_close();
}

/* ---- C04: socket options -------------------------------------------------- */

static void tweak_keepalive_cfg(e9p_tcp_config *c)
{
    cfg_base(c);
    c->keepalive_idle_s = 30;
    c->keepalive_intvl_s = 5;
    c->keepalive_cnt = 3;
    c->user_timeout_ms = 20000;
    c->sndbuf = 8192;
    c->rcvbuf = 8192;
    c->setup_timeout_ms = 0;
}

static void test_sockopt_effective_report(void)
{
    e9p_tcp_config cfg;
    e9p_tcp_server *srv;
    e9p_tcp_sockopt_report r;
    e9p_tcp_stats st;
    int err, fd;

    synth_init(&sy);
    tweak_keepalive_cfg(&cfg);
    reset_hooks();
    srv = e9p_tcp_create(&cfg, &err);
    CHECK(srv != NULL);
    CHECK(e9p_tcp_sockopts_last(srv, &r) == -1); /* nothing accepted yet */
    fd = dial(srv);
    CHECK(try_version(srv, fd) == 1);
    CHECK(e9p_tcp_sockopts_last(srv, &r) == 0);
    CHECK(r.nodelay == 1 && r.keepalive != 0);
    CHECK(r.keepidle_s == 30 && r.keepintvl_s == 5 && r.keepcnt == 3);
    CHECK(r.user_timeout_ms == 20000);
    CHECK(r.sndbuf > 0 && r.rcvbuf > 0); /* Linux doubles; only sanity here */
    CHECK(r.required_failed == 0 && r.optional_failed == 0 && !r.degraded);
    e9p_tcp_stats_get(srv, &st);
    CHECK(st.sockopt_required_failed == 0 && st.sockopt_optional_failed == 0);
    CHECK(st.sockopt_refused == 0 && st.sockopt_degraded == 0);
    close(fd);
    e9p_tcp_destroy(srv);
}

/* Each REQUIRED option, failing alone, refuses the connection by default. */
static void test_required_option_failure_refuses(void)
{
    static const struct { int level, name; const char *label; } opts[] = {
        {SOL_SOCKET, SO_KEEPALIVE, "SO_KEEPALIVE"},
        {IPPROTO_TCP, TCP_KEEPIDLE, "TCP_KEEPIDLE"},
        {IPPROTO_TCP, TCP_KEEPINTVL, "TCP_KEEPINTVL"},
        {IPPROTO_TCP, TCP_KEEPCNT, "TCP_KEEPCNT"},
        {IPPROTO_TCP, TCP_USER_TIMEOUT, "TCP_USER_TIMEOUT"},
    };
    unsigned i;
    for (i = 0; i < sizeof opts / sizeof opts[0]; i++) {
        e9p_tcp_config cfg;
        e9p_tcp_server *srv;
        e9p_tcp_stats st;
        int err, fd;
        synth_init(&sy);
        tweak_keepalive_cfg(&cfg);
        reset_hooks();
        srv = e9p_tcp_create(&cfg, &err);
        CHECK(srv != NULL);
        g_fail_opt_level = opts[i].level;
        g_fail_opt_name = opts[i].name;
        fd = dial(srv);
        if (try_version(srv, fd) != 0)
            fprintf(stderr, "  not refused: %s\n", opts[i].label);
        CHECK(try_version(srv, fd) != 1); /* never served */
        e9p_tcp_stats_get(srv, &st);
        CHECK(st.sockopt_required_failed == 1 && st.sockopt_refused == 1);
        CHECK(st.rejected == 1 && st.accepted == 0 && st.active == 0);
        CHECK(st.sockopt_degraded == 0);
        close(fd);
        /* the failure was per socket: once it stops, service resumes */
        g_fail_opt_level = g_fail_opt_name = -1;
        fd = dial(srv);
        CHECK(try_version(srv, fd) == 1);
        close(fd);
        e9p_tcp_destroy(srv);
    }
}

/* OPTIONAL options (TCP_NODELAY, buffers) only degrade latency/tests. */
static void test_optional_option_failure_serves(void)
{
    static const struct { int level, name; } opts[] = {
        {IPPROTO_TCP, TCP_NODELAY}, {SOL_SOCKET, SO_SNDBUF},
        {SOL_SOCKET, SO_RCVBUF},
    };
    unsigned i;
    for (i = 0; i < sizeof opts / sizeof opts[0]; i++) {
        e9p_tcp_config cfg;
        e9p_tcp_server *srv;
        e9p_tcp_stats st;
        e9p_tcp_sockopt_report r;
        int err, fd;
        synth_init(&sy);
        tweak_keepalive_cfg(&cfg);
        reset_hooks();
        srv = e9p_tcp_create(&cfg, &err);
        g_fail_opt_level = opts[i].level;
        g_fail_opt_name = opts[i].name;
        fd = dial(srv);
        CHECK(try_version(srv, fd) == 1);
        e9p_tcp_stats_get(srv, &st);
        CHECK(st.sockopt_optional_failed == 1 && st.sockopt_required_failed == 0);
        CHECK(st.sockopt_refused == 0 && st.sockopt_degraded == 0);
        CHECK(st.accepted == 1);
        CHECK(e9p_tcp_sockopts_last(srv, &r) == 0 && r.optional_failed == 1 &&
              !r.degraded);
        close(fd);
        e9p_tcp_destroy(srv);
    }
}

/* Opt-in degradation: served, counted, and the report shows the REAL value
 * (the kernel default), not the configured one. */
static void test_degraded_mode(void)
{
    e9p_tcp_config cfg;
    e9p_tcp_server *srv;
    e9p_tcp_stats st;
    e9p_tcp_sockopt_report r;
    int err, fd;

    synth_init(&sy);
    tweak_keepalive_cfg(&cfg);
    cfg.allow_degraded_sockopts = 1;
    reset_hooks();
    srv = e9p_tcp_create(&cfg, &err);
    g_fail_opt_level = IPPROTO_TCP;
    g_fail_opt_name = TCP_KEEPIDLE;
    fd = dial(srv);
    CHECK(try_version(srv, fd) == 1);
    e9p_tcp_stats_get(srv, &st);
    CHECK(st.sockopt_required_failed == 1 && st.sockopt_degraded == 1);
    CHECK(st.sockopt_refused == 0 && st.accepted == 1 && st.active == 1);
    CHECK(e9p_tcp_sockopts_last(srv, &r) == 0 && r.degraded &&
          r.required_failed == 1);
    CHECK(r.keepidle_s != 30); /* the configured value is NOT in force */
    close(fd);
    e9p_tcp_destroy(srv);

    /* Every option refused at once (a stack with none of them). */
    synth_init(&sy);
    tweak_keepalive_cfg(&cfg);
    cfg.allow_degraded_sockopts = 0;
    reset_hooks();
    srv = e9p_tcp_create(&cfg, &err);
    g_fail_all_opts = 1;
    fd = dial(srv);
    CHECK(try_version(srv, fd) != 1);
    e9p_tcp_stats_get(srv, &st);
    CHECK(st.sockopt_refused == 1 && st.accepted == 0);
    CHECK(st.sockopt_required_failed >= 4 && st.sockopt_optional_failed >= 3);
    close(fd);
    e9p_tcp_destroy(srv);

    /* No keepalive and no user timeout configured: nothing is REQUIRED, so
     * refusing every option still serves the connection. */
    synth_init(&sy);
    cfg_base(&cfg);
    cfg.keepalive_idle_s = 0;
    cfg.user_timeout_ms = 0;
    reset_hooks();
    srv = e9p_tcp_create(&cfg, &err);
    g_fail_all_opts = 1;
    fd = dial(srv);
    CHECK(try_version(srv, fd) == 1);
    e9p_tcp_stats_get(srv, &st);
    CHECK(st.sockopt_required_failed == 0 && st.sockopt_optional_failed == 1);
    close(fd);
    e9p_tcp_destroy(srv);
}

/* ======================================================================
 * M002-C: deterministic clock tests (R3, R4, C02, phase telemetry, C03)
 * ====================================================================== */

#define NOFID 0xffffffffu

static void putn(uint8_t *b, size_t *n, uint64_t v, int bytes)
{
    int i;
    for (i = 0; i < bytes; i++)
        b[(*n)++] = (uint8_t)(v >> (8 * i));
}

/* fmt: b h w q s D(ptr,len) as in tests/test_tcp.c */
static size_t mk(uint8_t *b, uint8_t type, uint16_t tag, const char *fmt, ...)
{
    size_t n = 4;
    va_list ap;
    va_start(ap, fmt);
    b[n++] = type;
    putn(b, &n, tag, 2);
    for (; *fmt; fmt++) {
        switch (*fmt) {
        case 'b': putn(b, &n, (unsigned)va_arg(ap, int), 1); break;
        case 'h': putn(b, &n, (unsigned)va_arg(ap, int), 2); break;
        case 'w': putn(b, &n, va_arg(ap, uint32_t), 4); break;
        case 'q': putn(b, &n, va_arg(ap, uint64_t), 8); break;
        case 's': {
            const char *t = va_arg(ap, const char *);
            size_t l = strlen(t);
            putn(b, &n, l, 2);
            memcpy(b + n, t, l);
            n += l;
            break;
        }
        case 'D': {
            const void *d = va_arg(ap, const void *);
            uint32_t l = va_arg(ap, uint32_t);
            putn(b, &n, l, 4);
            memcpy(b + n, d, l);
            n += l;
            break;
        }
        }
    }
    va_end(ap);
    put32(b, (uint32_t)n);
    return n;
}

static uint8_t g_tx[4096], g_rx[4096];

/* Send one request and read one reply, pumping the server with timeout 0.
 * Returns the reply type, 0 on EOF/reset, -1 on timeout. */
static int rpc(e9p_tcp_server *srv, int fd, size_t n)
{
    size_t have = 0, need = 4;
    int i;
    send(fd, g_tx, n, MSG_NOSIGNAL);
    for (i = 0; i < 2000; i++) {
        struct pollfd p = {fd, POLLIN, 0};
        ssize_t k;
        e9p_tcp_run_once(srv, 0);
        if (poll(&p, 1, 1) <= 0)
            continue;
        k = recv(fd, g_rx + have, need - have, 0);
        if (k == 0 || (k < 0 && errno != EAGAIN))
            return 0;
        if (k < 0)
            continue;
        have += (size_t)k;
        if (have == 4) {
            need = (size_t)g_rx[0] | (size_t)g_rx[1] << 8;
            if (need < 7 || need > sizeof g_rx)
                return -1;
        }
        if (have == need && have >= 7)
            return g_rx[4];
    }
    return -1;
}

static int do_version(e9p_tcp_server *srv, int fd)
{
    return rpc(srv, fd, mk(g_tx, 100, 0xffff, "ws", 4096u, "9P2000"));
}
static int do_attach(e9p_tcp_server *srv, int fd)
{
    return rpc(srv, fd, mk(g_tx, 104, 1, "wwss", 1u, NOFID, "nobody", ""));
}

/* Providers whose callbacks take (fake) time. */
static e9p_provider adv_prov;
static int32_t adv_read(void *ctx, const e9p_node *n, uint64_t off,
                        uint8_t *buf, uint32_t count)
{
    g_clock += g_read_adv;
    return synth_provider.read(ctx, n, off, buf, count);
}
static void adv_clunk(void *ctx, const e9p_node *n)
{
    g_clock += g_clunk_adv;
    synth_provider.clunk(ctx, n);
}
static void use_adv_provider(e9p_tcp_config *c)
{
    adv_prov = synth_provider;
    adv_prov.read = adv_read;
    adv_prov.clunk = adv_clunk;
    c->provider = &adv_prov;
}

static void cfg_clock(e9p_tcp_config *c)
{
    cfg_base(c);
    c->max_conns = 1;
    c->max_waiting = 1;
    c->grace_ms = 100000;
    c->setup_timeout_ms = 500;
    c->frame_timeout_ms = 0;
    c->send_timeout_ms = 0;
    use_adv_provider(c);
}

/* Established client with one open fid, so closing it runs a slow clunk. */
static void establish_with_open_fid(e9p_tcp_server *srv, int fd)
{
    CHECK(do_version(srv, fd) == 101);
    CHECK(do_attach(srv, fd) == 105);
    CHECK(rpc(srv, fd, mk(g_tx, 110, 2, "wwhs", 1u, 10u, 1, "version")) == 111);
    CHECK(rpc(srv, fd, mk(g_tx, 112, 3, "wb", 10u, 0)) == 113);
}

/* R3: the slot is freed by a closing client whose clunk takes 1000 ms (fake)
 * and the waiter's setup window is 500 ms. The newcomer must get its whole
 * window from the moment it is really promoted. */
static void r3_case(int via_hook);
static e9p_admit evict_first(void *u, const struct sockaddr *p, socklen_t pl,
                             uint32_t w, const e9p_tcp_conn_info *act,
                             unsigned n, int *slot)
{
    (void)u; (void)p; (void)pl; (void)w;
    if (n) {
        *slot = act[0].slot;
        return E9P_ADMIT_EVICT;
    }
    return E9P_ADMIT_HOLD;
}

static void r3_case(int via_hook)
{
    e9p_tcp_config cfg;
    e9p_tcp_server *srv;
    e9p_tcp_stats st;
    int err, a, b, i;

    synth_init(&sy);
    reset_hooks();
    cfg_clock(&cfg);
    if (via_hook)
        cfg.admit = evict_first;
    g_fake = 1;
    g_clock = 1000000;
    g_clunk_adv = 1000;
    srv = e9p_tcp_create(&cfg, &err);
    CHECK(srv != NULL);
    a = dial(srv);
    establish_with_open_fid(srv, a);
    g_clunk_adv = 0; /* only the close below is slow */
    b = dial(srv);   /* waiter */
    /* its Tversion is already sitting in the socket when it is promoted */
    send(b, g_tx, mk(g_tx, 100, 0xffff, "ws", 4096u, "9P2000"), MSG_NOSIGNAL);
    g_clunk_adv = via_hook ? 1000 : 0; /* the hook evicts during accept */
    pump(srv, 3);
    e9p_tcp_stats_get(srv, &st);
    if (!via_hook)
        CHECK(st.waiting == 1 && st.active == 1);
    g_clunk_adv = 1000;
    if (!via_hook)
        close(a); /* the slot is freed by the peer leaving */
    for (i = 0; i < 4; i++)
        e9p_tcp_run_once(srv, 0);
    e9p_tcp_stats_get(srv, &st);
    CHECK(st.setup_timeouts == 0);
    CHECK(st.active == 1 && st.waiting == 0);
    g_clunk_adv = 0;
    CHECK(rpc(srv, b, 0) == 101);        /* the Tversion queued while waiting */
    CHECK(do_attach(srv, b) == 105);     /* and the attach, inside its window */
    e9p_tcp_stats_get(srv, &st);
    CHECK(st.setup_timeouts == 0 && st.timeouts == 0 && st.active == 1);
    close(a);
    close(b);
    e9p_tcp_destroy(srv);
}

static void test_r3_promotion_clock(void)
{
    r3_case(0); /* freed by the peer closing */
    r3_case(1); /* freed by an admission hook eviction */
}

/* Strict version of the scenario: the newcomer is silent after Tversion, so
 * the full window must elapse AFTER promotion before it is reaped. */
static void test_r3_window_starts_at_promotion(void)
{
    e9p_tcp_config cfg;
    e9p_tcp_server *srv;
    e9p_tcp_stats st;
    int err, a, b, i;
    uint64_t t_promoted;

    synth_init(&sy);
    reset_hooks();
    cfg_clock(&cfg);
    g_fake = 1;
    g_clock = 5000000;
    g_clunk_adv = 0;
    srv = e9p_tcp_create(&cfg, &err);
    a = dial(srv);
    establish_with_open_fid(srv, a);
    b = dial(srv);
    send(b, g_tx, mk(g_tx, 100, 0xffff, "ws", 4096u, "9P2000"), MSG_NOSIGNAL);
    g_clock += 800; /* b has queued 800 ms: more than its setup window */
    g_clunk_adv = 1000;
    close(a);
    for (i = 0; i < 3; i++)
        e9p_tcp_run_once(srv, 0);
    t_promoted = g_clock; /* after the slow clunk */
    e9p_tcp_stats_get(srv, &st);
    CHECK(st.active == 1 && st.setup_timeouts == 0 && st.rejected == 0);
    g_clunk_adv = 0;
    g_clock = t_promoted + 499;
    e9p_tcp_run_once(srv, 0);
    e9p_tcp_stats_get(srv, &st);
    CHECK(st.active == 1 && st.setup_timeouts == 0);
    g_clock = t_promoted + 500;
    e9p_tcp_run_once(srv, 0);
    e9p_tcp_stats_get(srv, &st);
    CHECK(st.active == 0 && st.setup_timeouts == 1);
    close(b);
    e9p_tcp_destroy(srv);
}

/* Priority rule: a free slot promotes a waiter even if its grace period ran
 * out in the same instant; with the slot still taken the same waiter is
 * refused. (docs/transport.md section 4) */
static void test_grace_vs_free_slot_priority(void)
{
    e9p_tcp_config cfg;
    e9p_tcp_server *srv;
    e9p_tcp_stats st;
    int err, a, b;

    /* (1) slot taken by an established client, grace over: refused */
    synth_init(&sy);
    reset_hooks();
    cfg_clock(&cfg);
    cfg.grace_ms = 300;
    g_fake = 1;
    g_clock = 1000;
    srv = e9p_tcp_create(&cfg, &err);
    a = dial(srv);
    CHECK(do_version(srv, a) == 101 && do_attach(srv, a) == 105);
    b = dial(srv);
    pump(srv, 2);
    g_clock += 1000;
    e9p_tcp_run_once(srv, 0);
    e9p_tcp_stats_get(srv, &st);
    CHECK(st.rejected == 1 && st.waiting == 0 && st.active == 1);
    close(a);
    close(b);
    e9p_tcp_destroy(srv);

    /* (2) the slot is freed by the SETUP deadline in the same sweep in which
     * the waiter's grace has also run out: the free slot wins, the waiter is
     * promoted (expiry sweep first, then admission, docs/transport.md s.4) */
    synth_init(&sy);
    reset_hooks();
    cfg_clock(&cfg);
    cfg.grace_ms = 300;
    g_fake = 1;
    g_clock = 1000;
    srv = e9p_tcp_create(&cfg, &err);
    a = dial(srv); /* silent: setup window 500 */
    b = dial(srv);
    pump(srv, 2);
    e9p_tcp_stats_get(srv, &st);
    CHECK(st.active == 1 && st.waiting == 1);
    g_clock += 1000;
    e9p_tcp_run_once(srv, 0);
    e9p_tcp_stats_get(srv, &st);
    CHECK(st.setup_timeouts == 1 && st.rejected == 0);
    CHECK(st.active == 1 && st.waiting == 0); /* b promoted, with a fresh window */
    g_clock += 499;
    e9p_tcp_run_once(srv, 0);
    e9p_tcp_stats_get(srv, &st);
    CHECK(st.setup_timeouts == 1 && st.active == 1);
    close(a);
    close(b);
    e9p_tcp_destroy(srv);
}

/* R4: send deadline judged with a fresh clock before a POLLOUT write. */
static int send_case(uint64_t advance)
{
    e9p_tcp_config cfg;
    e9p_tcp_server *srv;
    e9p_tcp_stats st;
    int err, a, got;
    uint8_t b[64];

    synth_init(&sy);
    reset_hooks();
    cfg_clock(&cfg);
    cfg.setup_timeout_ms = 0;
    cfg.send_timeout_ms = 100;
    g_fake = 1;
    g_clock = 2000000;
    srv = e9p_tcp_create(&cfg, &err);
    a = dial(srv);
    CHECK(do_version(srv, a) == 101);
    CHECK(do_attach(srv, a) == 105);
    g_send_eagain = 1; /* the reply to the next request is left pending */
    send(a, g_tx, mk(g_tx, 124, 7, "w", 1u), MSG_NOSIGNAL);
    usleep(2000);
    e9p_tcp_run_once(srv, 0); /* ONE iteration: request in, reply queued */
    e9p_tcp_stats_get(srv, &st);
    CHECK(st.partial_sends == 1 && st.timeouts == 0);
    g_poll_advance = advance; /* poll() "slept" this long */
    e9p_tcp_run_once(srv, 0);
    g_poll_advance = 0;
    e9p_tcp_stats_get(srv, &st);
    {
        struct pollfd p = {a, POLLIN, 0};
        got = poll(&p, 1, 50) > 0 && recv(a, b, sizeof b, 0) > 4;
    }
    CHECK(got == (st.timeouts == 0));
    if (advance >= 100)
        CHECK(st.timeouts == 1 && st.active == 0);
    else
        CHECK(st.timeouts == 0 && st.active == 1);
    close(a);
    e9p_tcp_destroy(srv);
    return got;
}

static void test_r4_send_deadline_boundary(void)
{
    CHECK(send_case(99) == 1);   /* on time: delivered */
    CHECK(send_case(100) == 0);  /* exactly at the deadline: closed */
    CHECK(send_case(1000) == 0); /* late progress must not erase the delay */
}

/* M002-D R4: setup AND send deadlines both active while an Rversion is
 * pending. No byte may be written once EITHER has expired, whichever the
 * sweep would pick first; counted once. */
static int rversion_case(uint32_t setup_ms, uint32_t send_ms, uint64_t advance,
                         unsigned *timeouts, unsigned *setup_timeouts,
                         unsigned *active)
{
    e9p_tcp_config cfg;
    e9p_tcp_server *srv;
    e9p_tcp_stats st;
    int err, a, got = 0;
    uint8_t b[64];

    synth_init(&sy);
    reset_hooks();
    cfg_clock(&cfg);
    cfg.setup_timeout_ms = setup_ms;
    cfg.send_timeout_ms = send_ms;
    g_fake = 1;
    g_clock = 8000000;
    srv = e9p_tcp_create(&cfg, &err);
    a = dial(srv);
    pump(srv, 3); /* accept the connection first */
    g_send_eagain = 1; /* the Rversion is left pending */
    send(a, g_tx, mk(g_tx, 100, 0xffff, "ws", 4096u, "9P2000"), MSG_NOSIGNAL);
    usleep(2000);
    e9p_tcp_run_once(srv, 0);
    e9p_tcp_stats_get(srv, &st);
    CHECK(st.partial_sends == 1 && st.timeouts == 0);
    g_poll_advance = advance;
    e9p_tcp_run_once(srv, 0);
    g_poll_advance = 0;
    e9p_tcp_stats_get(srv, &st);
    {
        struct pollfd p = {a, POLLIN, 0};
        ssize_t k;
        if (poll(&p, 1, 50) > 0 && (k = recv(a, b, sizeof b, 0)) > 0)
            got = (int)k;
    }
    *timeouts = (unsigned)st.timeouts;
    *setup_timeouts = (unsigned)st.setup_timeouts;
    *active = st.active;
    close(a);
    e9p_tcp_destroy(srv);
    return got;
}

static void test_r4_simultaneous_deadlines(void)
{
    unsigned t, st_, act;
    /* setup off, send 100: expired by 500 -> nothing sent */
    CHECK(rversion_case(0, 100, 500, &t, &st_, &act) == 0);
    CHECK(t == 1 && st_ == 0 && act == 0);
    /* both active, nothing expired yet (99 < 100 < 500): delivered */
    CHECK(rversion_case(500, 100, 99, &t, &st_, &act) == 19);
    CHECK(t == 0 && act == 1);
    /* both expired (500 >= 100 and >= 500): NO bytes, one timeout */
    CHECK(rversion_case(500, 100, 500, &t, &st_, &act) == 0);
    CHECK(t == 1 && st_ == 1 && act == 0);
    /* equal deadlines: no bytes, one timeout */
    CHECK(rversion_case(500, 500, 500, &t, &st_, &act) == 0);
    CHECK(t == 1 && act == 0);
    /* only the send deadline expired while setup still has room */
    CHECK(rversion_case(5000, 100, 100, &t, &st_, &act) == 0);
    CHECK(t == 1 && st_ == 0 && act == 0);
    /* only the setup deadline expired while the send budget has room */
    CHECK(rversion_case(100, 5000, 100, &t, &st_, &act) == 0);
    CHECK(t == 1 && st_ == 1 && act == 0);
}

/* Control: an ESTABLISHED connection has no setup window; its pending reply is
 * still bounded by the send deadline alone and delivered when on time. */
static void test_r4_established_control(void)
{
    e9p_tcp_config cfg;
    e9p_tcp_server *srv;
    e9p_tcp_stats st;
    int err, a, got = 0;
    uint8_t b[64];

    synth_init(&sy);
    reset_hooks();
    cfg_clock(&cfg);
    cfg.setup_timeout_ms = 500;
    cfg.send_timeout_ms = 100;
    g_fake = 1;
    g_clock = 9000000;
    srv = e9p_tcp_create(&cfg, &err);
    a = dial(srv);
    CHECK(do_version(srv, a) == 101 && do_attach(srv, a) == 105);
    g_clock += 10000; /* far beyond the (now disarmed) setup window */
    g_send_eagain = 1;
    send(a, g_tx, mk(g_tx, 124, 7, "w", 1u), MSG_NOSIGNAL);
    usleep(2000);
    e9p_tcp_run_once(srv, 0);
    g_poll_advance = 99;
    e9p_tcp_run_once(srv, 0);
    g_poll_advance = 0;
    e9p_tcp_stats_get(srv, &st);
    {
        struct pollfd p = {a, POLLIN, 0};
        got = poll(&p, 1, 50) > 0 && recv(a, b, sizeof b, 0) > 4;
    }
    CHECK(got && st.timeouts == 0 && st.active == 1);
    close(a);
    e9p_tcp_destroy(srv);
}

/* R4 second half: a slow provider callback must not eat the send budget. */
static void test_r4_send_progress_dated_after_callback(void)
{
    e9p_tcp_config cfg;
    e9p_tcp_server *srv;
    e9p_tcp_stats st;
    int err, a;

    synth_init(&sy);
    reset_hooks();
    cfg_clock(&cfg);
    cfg.setup_timeout_ms = 0;
    cfg.send_timeout_ms = 500;
    g_fake = 1;
    g_clock = 3000000;
    srv = e9p_tcp_create(&cfg, &err);
    a = dial(srv);
    establish_with_open_fid(srv, a);
    g_read_adv = 1000; /* the provider read takes 1000 ms */
    g_send_eagain = 1;
    send(a, g_tx, mk(g_tx, 116, 9, "wqw", 10u, (uint64_t)0, 10u), MSG_NOSIGNAL);
    usleep(2000);
    e9p_tcp_run_once(srv, 0); /* ONE iteration: request in, reply queued */
    g_read_adv = 0;
    e9p_tcp_stats_get(srv, &st);
    CHECK(st.partial_sends == 1 && st.timeouts == 0 && st.active == 1);
    e9p_tcp_run_once(srv, 0); /* now the reply drains: it was queued just now */
    e9p_tcp_stats_get(srv, &st);
    CHECK(st.timeouts == 0 && st.active == 1);
    close(a);
    e9p_tcp_destroy(srv);
}

/* C02: the final pre-dispatch check. The frame completes inside the same recv
 * loop, then 1000 ms pass before dispatch: the sweep and the check at the top
 * of the iteration cannot see it, only the check right before dispatch. */
static void late_dispatch_case(int late)
{
    e9p_tcp_config cfg;
    e9p_tcp_server *srv;
    e9p_tcp_stats st;
    int err, a;

    synth_init(&sy);
    reset_hooks();
    cfg_clock(&cfg);
    cfg.setup_timeout_ms = 0;
    cfg.frame_timeout_ms = 400;
    g_fake = 1;
    g_clock = 4000000;
    srv = e9p_tcp_create(&cfg, &err);
    a = dial(srv);
    CHECK(do_version(srv, a) == 101);
    CHECK(do_attach(srv, a) == 105);
    CHECK(rpc(srv, a, mk(g_tx, 110, 2, "wwhss", 1u, 10u, 2, "gpio", "led")) == 111);
    CHECK(rpc(srv, a, mk(g_tx, 112, 3, "wb", 10u, 1)) == 113);
    g_recv_ok = 0;
    g_recv_adv_on = 2; /* 1st recv: header, 2nd: body completes the frame */
    g_recv_adv = late ? 1000 : 10;
    send(a, g_tx, mk(g_tx, 118, 4, "wqD", 10u, (uint64_t)0, "1", 1u), MSG_NOSIGNAL);
    e9p_tcp_run_once(srv, 0);
    g_recv_adv_on = 0;
    e9p_tcp_stats_get(srv, &st);
    if (late) {
        CHECK(sy.writes == 0 && sy.led == 0);
        CHECK(st.timeouts == 1 && st.active == 0);
    } else {
        CHECK(sy.writes == 1 && sy.led == 1);
        CHECK(st.timeouts == 0 && st.active == 1);
    }
    close(a);
    e9p_tcp_destroy(srv);
}

static void test_c02_final_predispatch_check(void)
{
    late_dispatch_case(0);
    late_dispatch_case(1);
}

/* Telemetry: only a Tversion the core really handled renegotiates. */
static void test_malformed_tversion_does_not_renegotiate(void)
{
    e9p_tcp_config cfg;
    e9p_tcp_server *srv;
    e9p_tcp_stats st;
    int err, a, remaining;
    static const uint8_t short_tversion[7] = {7, 0, 0, 0, 100, 0x34, 0x12};

    for (remaining = 0; remaining < 2; remaining++) {
        synth_init(&sy);
        reset_hooks();
        cfg_clock(&cfg);
        g_fake = 1;
        g_clock = 6000000;
        srv = e9p_tcp_create(&cfg, &err);
        a = dial(srv);
        CHECK(do_version(srv, a) == 101);
        CHECK(do_attach(srv, a) == 105);
        if (!remaining) /* last fid clunked: zero fids, still established */
            CHECK(rpc(srv, a, mk(g_tx, 120, 4, "w", 1u)) == 121);
        memcpy(g_tx, short_tversion, sizeof short_tversion);
        CHECK(rpc(srv, a, sizeof short_tversion) == 107); /* Rerror, no reset */
        e9p_tcp_stats_get(srv, &st);
        CHECK(st.renegotiations == 0);
        g_clock += 5000; /* far past the window: established stays exempt */
        e9p_tcp_run_once(srv, 0);
        e9p_tcp_stats_get(srv, &st);
        CHECK(st.setup_timeouts == 0 && st.active == 1);
        CHECK(rpc(srv, a, mk(g_tx, 124, 5, "w", 1u)) ==
              (remaining ? 125 : 107)); /* fid 1 gone in the first case */
        close(a);
        e9p_tcp_destroy(srv);
    }
    /* A Tversion the core handles but refuses (msize too small) DID reset. */
    synth_init(&sy);
    reset_hooks();
    cfg_clock(&cfg);
    g_fake = 1;
    g_clock = 6000000;
    srv = e9p_tcp_create(&cfg, &err);
    a = dial(srv);
    CHECK(do_version(srv, a) == 101 && do_attach(srv, a) == 105);
    CHECK(rpc(srv, a, mk(g_tx, 100, 0xffff, "ws", 100u, "9P2000")) == 107);
    e9p_tcp_stats_get(srv, &st);
    CHECK(st.renegotiations == 1);
    g_clock += 500;
    e9p_tcp_run_once(srv, 0);
    e9p_tcp_stats_get(srv, &st);
    CHECK(st.setup_timeouts == 1 && st.active == 0); /* new window applies */
    close(a);
    e9p_tcp_destroy(srv);
}

/* C03: a persistently failing accept() does not spin; the listener rests,
 * established sessions keep being served, and recovery is automatic. */
static void test_accept_error_pause(void)
{
    e9p_tcp_config cfg;
    e9p_tcp_server *srv;
    e9p_tcp_stats st;
    int err, a, i, pend;
    struct sockaddr_in addr;

    synth_init(&sy);
    reset_hooks();
    cfg_clock(&cfg);
    cfg.max_conns = 2;
    cfg.setup_timeout_ms = 0;
    g_fake = 1;
    g_clock = 7000000;
    srv = e9p_tcp_create(&cfg, &err);
    a = dial(srv);
    CHECK(do_version(srv, a) == 101 && do_attach(srv, a) == 105);
    memset(&addr, 0, sizeof addr);
    addr.sin_family = AF_INET;
    addr.sin_port = htons(e9p_tcp_port(srv));
    inet_pton(AF_INET, "127.0.0.1", &addr.sin_addr);
    pend = socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK, 0);
    (void)connect(pend, (struct sockaddr *)&addr, sizeof addr);
    usleep(2000);
    g_accept_errno = EMFILE;
    g_accept_calls = 0;
    g_poll_advance = 10; /* 10 ms per iteration */
    for (i = 0; i < 40; i++) {
        e9p_tcp_run_once(srv, 0);
        if (i % 8 == 0)
            CHECK(rpc(srv, a, mk(g_tx, 124, 5, "w", 1u)) == 125); /* served */
    }
    /* 40+ iterations x 10 ms = ~400 ms+ of fake time: at most ~5 attempts */
    CHECK(g_accept_calls >= 1 && g_accept_calls <= 8);
    e9p_tcp_stats_get(srv, &st);
    CHECK(st.accept_errors == g_accept_calls);
    g_accept_errno = 0;
    g_clock += 200;
    g_poll_advance = 0;
    for (i = 0; i < 5; i++)
        e9p_tcp_run_once(srv, 0);
    e9p_tcp_stats_get(srv, &st);
    CHECK(st.active == 2); /* the queued connection was admitted after all */
    close(pend);
    close(a);
    e9p_tcp_destroy(srv);
}

/* C04 limits and diagnostics */
static void test_sockopt_limits_and_readback(void)
{
    e9p_tcp_config cfg;
    e9p_tcp_server *srv;
    int err, fd;
    e9p_tcp_sockopt_report r;

    synth_init(&sy);
    reset_hooks();
    cfg_base(&cfg);
    cfg.user_timeout_ms = (uint32_t)INT_MAX + 1u;
    CHECK(e9p_tcp_create(&cfg, &err) == NULL && err == EINVAL);
    cfg.user_timeout_ms = 3000;
    srv = e9p_tcp_create(&cfg, &err);
    fd = dial(srv);
    CHECK(try_version(srv, fd) == 1);
    CHECK(e9p_tcp_sockopts_last(srv, &r) == 0 && r.user_timeout_ms == 3000);
    CHECK(!r.refused && !r.degraded && r.readback_failed == 0);
    close(fd);
    e9p_tcp_destroy(srv);

    /* a refused connection is flagged as such in the report */
    cfg_base(&cfg);
    reset_hooks();
    srv = e9p_tcp_create(&cfg, &err);
    g_fail_opt_level = IPPROTO_TCP;
    g_fail_opt_name = TCP_KEEPCNT;
    fd = dial(srv);
    CHECK(try_version(srv, fd) != 1);
    CHECK(e9p_tcp_sockopts_last(srv, &r) == 0 && r.refused && r.degraded);
    close(fd);
    e9p_tcp_destroy(srv);
}

/* M04: the server log carries the msize values really exchanged. */
static void test_version_log_has_both_msizes(void)
{
    e9p_tcp_config cfg;
    e9p_tcp_server *srv;
    int err, a;
    char line[256];
    int found = 0;
    FILE *f = tmpfile();

    synth_init(&sy);
    reset_hooks();
    cfg_base(&cfg);
    cfg.msize_max = 4096;
    cfg.log = f;
    cfg.log_level = 1;
    srv = e9p_tcp_create(&cfg, &err);
    a = dial(srv);
    CHECK(rpc(srv, a, mk(g_tx, 100, 0xffff, "ws", 8192u, "9P2000")) == 101);
    rewind(f);
    while (fgets(line, sizeof line, f))
        if ((strstr)(line, "Tversion msize=8192 -> Rversion msize=4096"))
            found++;
    CHECK(found == 1);
    close(a);
    e9p_tcp_destroy(srv);
    fclose(f);
}

int main(void)
{
    test_alloc_failure_sweep();
    test_create_failure_after_allocation();
    test_close_accounting();
    test_sockopt_effective_report();
    test_required_option_failure_refuses();
    test_optional_option_failure_serves();
    test_degraded_mode();
    test_r3_promotion_clock();
    test_r3_window_starts_at_promotion();
    test_grace_vs_free_slot_priority();
    test_r4_send_deadline_boundary();
    test_r4_send_progress_dated_after_callback();
    test_r4_simultaneous_deadlines();
    test_r4_established_control();
    test_c02_final_predispatch_check();
    test_malformed_tversion_does_not_renegotiate();
    test_accept_error_pause();
    test_sockopt_limits_and_readback();
    test_version_log_has_both_msizes();
    printf("test_tcp_faults: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
