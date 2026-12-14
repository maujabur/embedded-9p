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
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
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

static void reset_hooks(void)
{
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

/* Make descriptor 0 a known pipe end that the server never owns. */
static void fd0_guard_open(void)
{
    int p[2];
    struct stat st;
    saved_fd0 = dup(0); /* -1 if 0 was closed */
    if (pipe(p) != 0) {
        perror("pipe");
        exit(2);
    }
    dup2(p[0], 0);
    close(p[0]);
    close(p[1]);
    fstat(0, &st);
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
    for (fd = 0; fd < 256; fd++)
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

int main(void)
{
    test_alloc_failure_sweep();
    test_create_failure_after_allocation();
    test_close_accounting();
    test_sockopt_effective_report();
    test_required_option_failure_refuses();
    test_optional_option_failure_serves();
    test_degraded_mode();
    printf("test_tcp_faults: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
