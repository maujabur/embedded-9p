/* SPDX-License-Identifier: MIT */
/*
 * Transport tests over real loopback TCP sockets. The client side encodes
 * requests by hand (not with the codec under test) and the server is pumped
 * from the same thread, so every scenario is deterministic.
 *
 * These tests exercise the TRANSPORT. They are not a substitute for the
 * Linux mount test (docs/linux-mount.md, tests/mount_smoke.sh).
 */
#define _GNU_SOURCE
#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <poll.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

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

/* ---- hand encoder ----------------------------------------------------- */

static void put(uint8_t *b, size_t *n, uint64_t v, int bytes)
{
    int i;
    for (i = 0; i < bytes; i++)
        b[(*n)++] = (uint8_t)(v >> (8 * i));
}

/* fmt: b=u8 h=u16 w=u32 q=u64 s=string D=count[4]+data(ptr,len) */
static size_t mk(uint8_t *b, uint8_t type, uint16_t tag, const char *fmt, ...)
{
    size_t n = 4;
    va_list ap;
    va_start(ap, fmt);
    b[n++] = type;
    put(b, &n, tag, 2);
    for (; *fmt; fmt++) {
        switch (*fmt) {
        case 'b': put(b, &n, (unsigned)va_arg(ap, int), 1); break;
        case 'h': put(b, &n, (unsigned)va_arg(ap, int), 2); break;
        case 'w': put(b, &n, va_arg(ap, uint32_t), 4); break;
        case 'q': put(b, &n, va_arg(ap, uint64_t), 8); break;
        case 's': {
            const char *s = va_arg(ap, const char *);
            size_t l = strlen(s);
            put(b, &n, l, 2);
            memcpy(b + n, s, l);
            n += l;
            break;
        }
        case 'D': {
            const void *p = va_arg(ap, const void *);
            uint32_t l = va_arg(ap, uint32_t);
            put(b, &n, l, 4);
            memcpy(b + n, p, l);
            n += l;
            break;
        }
        }
    }
    va_end(ap);
    {
        size_t z = 0;
        put(b, &z, n, 4);
    }
    return n;
}

static uint32_t rd32(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 |
           (uint32_t)p[3] << 24;
}

/* ---- harness ---------------------------------------------------------- */

typedef struct env {
    synth sy;
    e9p_tcp_server *srv;
    e9p_tcp_config cfg;
} env;

static void env_open(env *e, void (*tweak)(e9p_tcp_config *))
{
    int err = 0;
    memset(e, 0, sizeof *e);
    synth_init(&e->sy);
    e9p_tcp_config_default(&e->cfg);
    e->cfg.port = 0;
    e->cfg.provider = &synth_provider;
    e->cfg.provider_ctx = &e->sy;
    e->cfg.grace_ms = 300;
    e->cfg.frame_timeout_ms = 400;
    e->cfg.send_timeout_ms = 0;
    if (tweak)
        tweak(&e->cfg);
    e->srv = e9p_tcp_create(&e->cfg, &err);
    if (!e->srv) {
        fprintf(stderr, "cannot create server: %s\n", strerror(err));
        exit(1);
    }
    e->sy.srv = e->srv;
}

static void pump(env *e, int ms)
{
    struct timespec t0, t1;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    do {
        e9p_tcp_run_once(e->srv, 1);
        clock_gettime(CLOCK_MONOTONIC, &t1);
    } while ((t1.tv_sec - t0.tv_sec) * 1000 +
                 (t1.tv_nsec - t0.tv_nsec) / 1000000 < ms);
}

static int dial(env *e)
{
    struct sockaddr_in a;
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET;
    a.sin_port = htons(e9p_tcp_port(e->srv));
    inet_pton(AF_INET, "127.0.0.1", &a.sin_addr);
    if (connect(fd, (struct sockaddr *)&a, sizeof a) < 0) {
        perror("connect");
        exit(1);
    }
    pump(e, 5); /* let the server accept */
    return fd;
}

static void send_all(env *e, int fd, const uint8_t *b, size_t n)
{
    size_t off = 0;
    while (off < n) {
        ssize_t k = send(fd, b + off, n - off, MSG_NOSIGNAL | MSG_DONTWAIT);
        if (k > 0)
            off += (size_t)k;
        else if (errno == EAGAIN)
            pump(e, 1);
        else
            return;
        e9p_tcp_run_once(e->srv, 0);
    }
}

/* Receive exactly n bytes while pumping the server. Returns n, 0 on EOF,
 * -1 on timeout, -2 on error. */
static ssize_t recv_n(env *e, int fd, uint8_t *b, size_t n, int timeout_ms)
{
    size_t off = 0;
    int waited = 0;
    while (off < n) {
        struct pollfd p = {fd, POLLIN, 0};
        ssize_t k;
        e9p_tcp_run_once(e->srv, 0);
        if (poll(&p, 1, 1) <= 0) {
            if (++waited > timeout_ms)
                return -1;
            continue;
        }
        k = recv(fd, b + off, n - off, 0);
        if (k == 0)
            return 0;
        if (k < 0)
            return errno == ECONNRESET ? 0 : -2;
        off += (size_t)k;
    }
    return (ssize_t)n;
}

/* Returns frame length, 0 on EOF, -1 on timeout. */
static ssize_t recv_frame(env *e, int fd, uint8_t *b, size_t cap, int to)
{
    ssize_t k = recv_n(e, fd, b, 4, to);
    uint32_t sz;
    if (k <= 0)
        return k;
    sz = rd32(b);
    if (sz < 7 || sz > cap)
        return -2;
    k = recv_n(e, fd, b + 4, sz - 4, to);
    return k > 0 ? (ssize_t)sz : k;
}

static uint8_t rx[16384], tx[16384];

/* One request, one reply; returns the reply type or -1. */
static int rpc(env *e, int fd, size_t n)
{
    ssize_t k;
    send_all(e, fd, tx, n);
    k = recv_frame(e, fd, rx, sizeof rx, 2000);
    return k > 0 ? rx[4] : -1;
}

#define NOFID 0xffffffffu

static int handshake(env *e, int fd, uint32_t msize)
{
    size_t n = mk(tx, 100, 0xffff, "ws", msize, "9P2000");
    if (rpc(e, fd, n) != 101)
        return -1;
    n = mk(tx, 104, 1, "wwss", 1u, NOFID, "nobody", "");
    return rpc(e, fd, n) == 105 ? 0 : -1;
}

static int walk_open_read(env *e, int fd, uint32_t fid, const char *name,
                          char *out, size_t cap)
{
    size_t n;
    uint32_t cnt;
    n = mk(tx, 110, 2, "wwhs", 1u, fid, 1, name);
    if (rpc(e, fd, n) != 111)
        return -1;
    n = mk(tx, 112, 3, "wb", fid, 0);
    if (rpc(e, fd, n) != 113)
        return -1;
    n = mk(tx, 116, 4, "wqw", fid, (uint64_t)0, 4000u);
    if (rpc(e, fd, n) != 117)
        return -1;
    cnt = rd32(rx + 7);
    if (cnt >= cap)
        return -1;
    memcpy(out, rx + 11, cnt);
    out[cnt] = 0;
    n = mk(tx, 120, 5, "w", fid);
    if (rpc(e, fd, n) != 121)
        return -1;
    return (int)cnt;
}

static int err_text_is(const char *want)
{
    uint32_t l;
    if (rx[4] != 107)
        return 0;
    l = (uint32_t)(rx[7] | (rx[8] << 8));
    return l == strlen(want) && !memcmp(rx + 9, want, l);
}

/* ---- tests ------------------------------------------------------------ */

static void test_basic_and_fragmentation(void)
{
    env e;
    int fd;
    char out[256];
    size_t n, i;
    env_open(&e, NULL);
    fd = dial(&e);
    CHECK(handshake(&e, fd, 8192) == 0);
    CHECK(walk_open_read(&e, fd, 10, "version", out, sizeof out) == 20);
    CHECK(!strcmp(out, "embedded-9p synth 0\n"));

    /* Byte-by-byte delivery of a complete request. */
    n = mk(tx, 110, 7, "wwhs", 1u, 11u, 1, "version");
    for (i = 0; i < n; i++) {
        send_all(&e, fd, tx + i, 1);
        pump(&e, 1);
    }
    CHECK(recv_frame(&e, fd, rx, sizeof rx, 2000) > 0 && rx[4] == 111);

    /* Two requests in a single send(): both must be answered, in order. */
    {
        uint8_t two[64];
        size_t a = mk(two, 124, 8, "w", 11u);
        size_t b = mk(two + a, 120, 9, "w", 11u);
        send_all(&e, fd, two, a + b);
        CHECK(recv_frame(&e, fd, rx, sizeof rx, 2000) > 0 && rx[4] == 125 &&
              rx[5] == 8);
        CHECK(recv_frame(&e, fd, rx, sizeof rx, 2000) > 0 && rx[4] == 121 &&
              rx[5] == 9);
    }
    close(fd);
    e9p_tcp_destroy(e.srv);
}

static void tweak_small_bufs(e9p_tcp_config *c)
{
    c->sndbuf = 4096;
    c->rcvbuf = 4096;
    c->send_timeout_ms = 5000;
}

static void test_partial_send(void)
{
    env e;
    int fd, small = 2048;
    size_t n, got = 0, i;
    e9p_tcp_stats st;
    uint8_t big[16384];
    env_open(&e, tweak_small_bufs);
    fd = socket(AF_INET, SOCK_STREAM, 0);
    setsockopt(fd, SOL_SOCKET, SO_RCVBUF, &small, sizeof small);
    {
        struct sockaddr_in a;
        memset(&a, 0, sizeof a);
        a.sin_family = AF_INET;
        a.sin_port = htons(e9p_tcp_port(e.srv));
        inet_pton(AF_INET, "127.0.0.1", &a.sin_addr);
        CHECK(connect(fd, (struct sockaddr *)&a, sizeof a) == 0);
    }
    pump(&e, 5);
    CHECK(handshake(&e, fd, 8192) == 0);
    n = mk(tx, 110, 2, "wwhs", 1u, 10u, 1, "pattern");
    CHECK(rpc(&e, fd, n) == 111);
    n = mk(tx, 112, 3, "wb", 10u, 0);
    CHECK(rpc(&e, fd, n) == 113);
    /* Ask for a full frame, then do NOT read for a while: the reply cannot
     * fit the socket buffers, so the server must queue the remainder. */
    n = mk(tx, 116, 4, "wqw", 10u, (uint64_t)0, 8000u);
    send_all(&e, fd, tx, n);
    pump(&e, 100);
    e9p_tcp_stats_get(e.srv, &st);
    CHECK(st.partial_sends >= 1);
    CHECK(recv_n(&e, fd, big, 4, 2000) == 4);
    {
        uint32_t sz = rd32(big);
        CHECK(sz == 11u + 8000u);
        CHECK(recv_n(&e, fd, big + 4, sz - 4, 3000) == (ssize_t)(sz - 4));
        for (i = 0; i < 8000; i++)
            if (big[11 + i] != synth_pattern_byte(i)) {
                got = i + 1;
                break;
            }
        CHECK(got == 0);
    }
    /* The connection still works afterwards. */
    n = mk(tx, 120, 5, "w", 10u);
    CHECK(rpc(&e, fd, n) == 121);
    close(fd);
    e9p_tcp_destroy(e.srv);
}

static void test_disconnect_and_recovery(void)
{
    env e;
    int fd;
    size_t n;
    e9p_tcp_stats st;
    env_open(&e, NULL);

    /* Disconnect with an open fid: the provider must see the clunk. */
    fd = dial(&e);
    CHECK(handshake(&e, fd, 8192) == 0);
    n = mk(tx, 110, 2, "wwhs", 1u, 10u, 1, "scratch");
    CHECK(rpc(&e, fd, n) == 111);
    n = mk(tx, 112, 3, "wb", 10u, 2);
    CHECK(rpc(&e, fd, n) == 113);
    CHECK(e.sy.opens == 1 && e.sy.clunks == 0);
    close(fd);
    pump(&e, 30);
    CHECK(e.sy.clunks == 1);
    e9p_tcp_stats_get(e.srv, &st);
    CHECK(st.active == 0);

    /* Disconnect in the middle of a frame. */
    fd = dial(&e);
    n = mk(tx, 100, 0xffff, "ws", 8192u, "9P2000");
    send_all(&e, fd, tx, n - 3);
    pump(&e, 10);
    close(fd);
    pump(&e, 30);
    e9p_tcp_stats_get(e.srv, &st);
    CHECK(st.active == 0);

    /* A fresh connection starts clean: attach before version is refused. */
    fd = dial(&e);
    n = mk(tx, 104, 1, "wwss", 1u, NOFID, "nobody", "");
    CHECK(rpc(&e, fd, n) == 107);
    CHECK(err_text_is("protocol botch"));
    CHECK(handshake(&e, fd, 8192) == 0);
    close(fd);
    e9p_tcp_destroy(e.srv);
}

static void test_bad_framing_and_timeouts(void)
{
    env e;
    int fd;
    uint8_t b[16];
    e9p_tcp_stats st;
    env_open(&e, NULL);

    /* Size field below the minimum header. */
    fd = dial(&e);
    memset(b, 0, sizeof b);
    b[0] = 3;
    send_all(&e, fd, b, 4);
    CHECK(recv_n(&e, fd, b, 1, 1000) == 0); /* server closed */
    close(fd);

    /* Size field above msize_max. */
    fd = dial(&e);
    memset(b, 0, sizeof b);
    b[0] = 0xff;
    b[1] = 0xff;
    b[2] = 0x01;
    send_all(&e, fd, b, 4);
    CHECK(recv_n(&e, fd, b, 1, 1000) == 0);
    close(fd);
    e9p_tcp_stats_get(e.srv, &st);
    CHECK(st.drops == 2);

    /* A stalled partial frame is cut after frame_timeout_ms (400). */
    fd = dial(&e);
    send_all(&e, fd, (const uint8_t *)"\x20\x00", 2);
    CHECK(recv_n(&e, fd, b, 1, 1500) == 0);
    close(fd);
    e9p_tcp_stats_get(e.srv, &st);
    CHECK(st.timeouts == 1);

    /* An idle connection must NOT be cut: wait well beyond the timeout. */
    fd = dial(&e);
    CHECK(handshake(&e, fd, 8192) == 0);
    pump(&e, 900);
    {
        size_t n = mk(tx, 124, 3, "w", 1u);
        CHECK(rpc(&e, fd, n) == 125);
    }
    close(fd);
    e9p_tcp_destroy(e.srv);
}

static void tweak_fids32(e9p_tcp_config *c)
{
    c->max_fids = 32; /* reduced profile */
}

static void test_fid_exhaustion(void)
{
    env e;
    int fd;
    uint32_t i, ok = 0;
    size_t n;
    e9p_tcp_stats st;
    env_open(&e, tweak_fids32);
    fd = dial(&e);
    CHECK(handshake(&e, fd, 8192) == 0); /* uses fid 1 */
    for (i = 0; i < 40; i++) {
        n = mk(tx, 110, 2, "wwh", 1u, 100u + i, 0);
        if (rpc(&e, fd, n) == 111)
            ok++;
        else
            break;
    }
    CHECK(ok == 31); /* 32 fids, one is the attach fid */
    CHECK(err_text_is("Too many open files"));
    e9p_tcp_stats_get(e.srv, &st);
    CHECK(st.peak_fids == 32);
    /* Clunk one; the table accepts a new fid again. */
    n = mk(tx, 120, 3, "w", 100u);
    CHECK(rpc(&e, fd, n) == 121);
    n = mk(tx, 110, 4, "wwh", 1u, 999u, 0);
    CHECK(rpc(&e, fd, n) == 111);
    close(fd);
    e9p_tcp_destroy(e.srv);
}

/* Default configuration: 64 fids. */
static void test_default_fids(void)
{
    env e;
    int fd;
    uint32_t i, ok = 0;
    size_t n;
    env_open(&e, NULL);
    CHECK(e.cfg.max_fids == 64);
    fd = dial(&e);
    CHECK(handshake(&e, fd, 8192) == 0);
    for (i = 0; i < 80; i++) {
        n = mk(tx, 110, 2, "wwh", 1u, 100u + i, 0);
        if (rpc(&e, fd, n) != 111)
            break;
        ok++;
    }
    CHECK(ok == 63);
    close(fd);
    e9p_tcp_destroy(e.srv);
}

/* Tstat over the wire reports the provider's length (offset 42 in Rstat). */
static void test_stat_length(void)
{
    env e;
    int fd;
    size_t n;
    static const struct { const char *name; uint32_t len; } want[] = {
        {"version", 20}, {"status", 62}, {"pattern", 1048576}, {"sink", 0},
    };
    unsigned i;
    env_open(&e, NULL);
    fd = dial(&e);
    CHECK(handshake(&e, fd, 8192) == 0);
    for (i = 0; i < sizeof want / sizeof want[0]; i++) {
        n = mk(tx, 110, 2, "wwhs", 1u, 20u + i, 1, want[i].name);
        CHECK(rpc(&e, fd, n) == 111);
        n = mk(tx, 124, 3, "w", 20u + i);
        CHECK(rpc(&e, fd, n) == 125);
        CHECK(rd32(rx + 42) == want[i].len && rd32(rx + 46) == 0);
    }
    /* scratch follows what was written and truncated */
    n = mk(tx, 110, 2, "wwhs", 1u, 30u, 1, "scratch");
    CHECK(rpc(&e, fd, n) == 111);
    n = mk(tx, 112, 3, "wb", 30u, 1);
    CHECK(rpc(&e, fd, n) == 113);
    n = mk(tx, 118, 4, "wqD", 30u, (uint64_t)0, "hello\n", 6u);
    CHECK(rpc(&e, fd, n) == 119);
    n = mk(tx, 124, 5, "w", 30u);
    CHECK(rpc(&e, fd, n) == 125 && rd32(rx + 42) == 6);
    close(fd);
    e9p_tcp_destroy(e.srv);
}

static void tweak_admission(e9p_tcp_config *c)
{
    c->max_conns = 1;
    c->max_waiting = 1;
    c->grace_ms = 300;
}

static void test_admission_reject_new(void)
{
    env e;
    int a, b, c;
    uint8_t buf[8];
    e9p_tcp_stats st;
    env_open(&e, tweak_admission);
    a = dial(&e);
    CHECK(handshake(&e, a, 8192) == 0);
    b = dial(&e); /* held in the wait queue */
    c = dial(&e); /* wait queue is full: refused at once */
    e9p_tcp_stats_get(e.srv, &st);
    CHECK(st.active == 1 && st.waiting == 1 && st.rejected == 1);
    CHECK(recv_n(&e, c, buf, 1, 1000) == 0);

    /* The existing session is untouched by the newcomers. */
    {
        size_t n = mk(tx, 124, 3, "w", 1u);
        CHECK(rpc(&e, a, n) == 125);
    }
    /* Grace expires: b is closed, a still works. */
    CHECK(recv_n(&e, b, buf, 1, 1500) == 0);
    e9p_tcp_stats_get(e.srv, &st);
    CHECK(st.waiting == 0 && st.active == 1 && st.rejected == 2);
    close(b);
    close(c);

    /* A waiter that arrives and then the old client leaves: it is promoted
     * and served within the grace period. */
    b = dial(&e);
    close(a);
    pump(&e, 20);
    CHECK(handshake(&e, b, 8192) == 0);
    e9p_tcp_stats_get(e.srv, &st);
    CHECK(st.active == 1 && st.waiting == 0);
    close(b);
    e9p_tcp_destroy(e.srv);
}

static e9p_admit evict_idle(void *user, const struct sockaddr *peer,
                            socklen_t pl, uint32_t waited,
                            const e9p_tcp_conn_info *act, unsigned n,
                            int *slot)
{
    (void)user; (void)peer; (void)pl; (void)waited;
    if (n && act[0].idle_ms >= 100) {
        *slot = act[0].slot;
        return E9P_ADMIT_EVICT;
    }
    return E9P_ADMIT_HOLD;
}

static void tweak_evict(e9p_tcp_config *c)
{
    tweak_admission(c);
    c->admit = evict_idle;
    c->grace_ms = 2000;
}

static void test_admission_hook_evicts_idle(void)
{
    env e;
    int a, b;
    uint8_t buf[8];
    e9p_tcp_stats st;
    env_open(&e, tweak_evict);
    a = dial(&e);
    CHECK(handshake(&e, a, 8192) == 0);
    b = dial(&e);
    CHECK(handshake(&e, b, 8192) == 0); /* waits until a is idle 100 ms */
    e9p_tcp_stats_get(e.srv, &st);
    CHECK(st.evicted == 1 && st.active == 1);
    CHECK(recv_n(&e, a, buf, 1, 1000) == 0);
    close(a);
    close(b);
    e9p_tcp_destroy(e.srv);
}

static void tweak_four(e9p_tcp_config *c)
{
    c->max_conns = 4;
    c->max_waiting = 0;
}

static void test_concurrent_clients(void)
{
    env e;
    int fd[4], i, round;
    char out[256];
    e9p_tcp_stats st;
    env_open(&e, tweak_four);
    for (i = 0; i < 4; i++) {
        fd[i] = dial(&e);
        CHECK(handshake(&e, fd[i], 4096) == 0);
    }
    for (round = 0; round < 50; round++)
        for (i = 0; i < 4; i++) {
            CHECK(walk_open_read(&e, fd[i], 10, "status", out, sizeof out) == 62);
            CHECK(walk_open_read(&e, fd[i], 11, "version", out, sizeof out) ==
                  20);
        }
    e9p_tcp_stats_get(e.srv, &st);
    CHECK(st.active == 4 && st.peak_active == 4);
    for (i = 0; i < 4; i++)
        close(fd[i]);
    pump(&e, 30);
    CHECK(e.sy.opens == e.sy.clunks);
    e9p_tcp_destroy(e.srv);
}

/* What the Linux client sends for "echo x > scratch": a length-only Twstat
 * (with mtime) before the write. Found by the first real mount. */
static void test_truncate_wstat(void)
{
    env e;
    int fd;
    size_t n, k = 0;
    uint8_t st[64];
    env_open(&e, NULL);
    fd = dial(&e);
    CHECK(handshake(&e, fd, 8192) == 0);
    n = mk(tx, 110, 2, "wwhs", 1u, 10u, 1, "scratch");
    CHECK(rpc(&e, fd, n) == 111);
    n = mk(tx, 112, 3, "wb", 10u, 1);
    CHECK(rpc(&e, fd, n) == 113);
    n = mk(tx, 118, 4, "wqD", 10u, (uint64_t)0, "hello\n", 6u);
    CHECK(rpc(&e, fd, n) == 119);
    CHECK(e.sy.scratch_len == 6);
    /* Twstat: stat[n] = size[2] type[2] dev[4] qid[13] mode[4] atime[4]
     * mtime[4] length[8] name uid gid muid (4 empty strings). */
    put(st, &k, 0, 2); /* patched below */
    put(st, &k, 0xffff, 2);
    put(st, &k, 0xffffffffu, 4);
    st[k++] = 0xff;
    put(st, &k, 0xffffffffu, 4);
    put(st, &k, 0xffffffffffffffffull, 8);
    put(st, &k, 0xffffffffu, 4); /* mode */
    put(st, &k, 0xffffffffu, 4); /* atime */
    put(st, &k, 1234, 4);        /* mtime, as the VFS adds it */
    put(st, &k, 0, 8);           /* length 0 */
    put(st, &k, 0, 8);           /* four empty strings */
    st[0] = (uint8_t)(k - 2);
    st[1] = 0;
    /* Twstat by hand: fid[4] nstat[2] stat[nstat] */
    {
        size_t z = 0;
        put(tx, &z, 0, 4);
        tx[z++] = 126;
        put(tx, &z, 5, 2);
        put(tx, &z, 10, 4);
        put(tx, &z, k, 2);
        memcpy(tx + z, st, k);
        z += k;
        {
            size_t w = 0;
            put(tx, &w, z, 4);
        }
        n = z;
    }
    CHECK(rpc(&e, fd, n) == 127);
    CHECK(e.sy.scratch_len == 0);
    close(fd);
    e9p_tcp_destroy(e.srv);
}

/* Length-only Twstat (every other field "don't touch"), built by hand. */
static size_t mk_wstat_length(uint8_t *b, uint16_t tag, uint32_t fid,
                              uint64_t len)
{
    uint8_t st[64];
    size_t k = 0, z = 0;
    put(st, &k, 0, 2); /* patched below */
    put(st, &k, 0xffff, 2);
    put(st, &k, 0xffffffffu, 4);
    st[k++] = 0xff;
    put(st, &k, 0xffffffffu, 4);
    put(st, &k, 0xffffffffffffffffull, 8);
    put(st, &k, 0xffffffffu, 4); /* mode  */
    put(st, &k, 0xffffffffu, 4); /* atime */
    put(st, &k, 0xffffffffu, 4); /* mtime */
    put(st, &k, len, 8);
    put(st, &k, 0, 8); /* four empty strings */
    st[0] = (uint8_t)(k - 2);
    st[1] = 0;
    put(b, &z, 0, 4);
    b[z++] = 126;
    put(b, &z, tag, 2);
    put(b, &z, fid, 4);
    put(b, &z, k, 2);
    memcpy(b + z, st, k);
    z += k;
    z = 0;
    put(b, &z, 4 + 1 + 2 + 4 + 2 + k, 4);
    return 4 + 1 + 2 + 4 + 2 + k;
}

/* Read scratch back through the wire and compare with `want`. */
static int scratch_is(env *e, int fd, uint32_t fid, const char *want)
{
    size_t n = mk(tx, 116, 90, "wqw", fid, (uint64_t)0, 100u);
    uint32_t cnt;
    if (rpc(e, fd, n) != 117)
        return 0;
    cnt = rd32(rx + 7);
    if (cnt != strlen(want) || memcmp(rx + 11, want, cnt))
        return 0;
    n = mk(tx, 124, 91, "w", fid);
    return rpc(e, fd, n) == 125 && rd32(rx + 42) == strlen(want) &&
           rd32(rx + 46) == 0;
}

/* C06: an empty write must not change the content or length of scratch,
 * whatever the offset; the reply is a well-formed Rwrite with count 0. */
static void test_empty_write(void)
{
    env e;
    int fd, i;
    size_t n;
    static const uint64_t offs[] = {100, 3, 16384, 0xffffffffull,
                                    0xffffffffffffffffull};
    env_open(&e, NULL);
    fd = dial(&e);
    CHECK(handshake(&e, fd, 8192) == 0);
    n = mk(tx, 110, 2, "wwhs", 1u, 10u, 1, "scratch");
    CHECK(rpc(&e, fd, n) == 111);
    n = mk(tx, 112, 3, "wb", 10u, 2);
    CHECK(rpc(&e, fd, n) == 113);
    n = mk(tx, 118, 4, "wqD", 10u, (uint64_t)0, "abc", 3u);
    CHECK(rpc(&e, fd, n) == 119);
    CHECK(e.sy.scratch_len == 3 && scratch_is(&e, fd, 10, "abc"));
    for (i = 0; i < (int)(sizeof offs / sizeof offs[0]); i++) {
        n = mk(tx, 118, 5, "wqD", 10u, offs[i], "", 0u);
        CHECK(rpc(&e, fd, n) == 119);
        CHECK(rx[4] == 119 && rd32(rx) == 11 && rd32(rx + 7) == 0);
        CHECK(e.sy.scratch_len == 3 && scratch_is(&e, fd, 10, "abc"));
    }
    close(fd);
    e9p_tcp_destroy(e.srv);
}

/* Provider obligation (M001-R, C07): a refused truncate leaves content and
 * length unchanged, over the wire, and the session stays usable. */
static void test_truncate_failure_preserves(void)
{
    env e;
    int fd;
    size_t n;
    env_open(&e, NULL);
    fd = dial(&e);
    CHECK(handshake(&e, fd, 8192) == 0);
    n = mk(tx, 110, 2, "wwhs", 1u, 10u, 1, "scratch");
    CHECK(rpc(&e, fd, n) == 111);
    n = mk(tx, 112, 3, "wb", 10u, 2);
    CHECK(rpc(&e, fd, n) == 113);
    n = mk(tx, 118, 4, "wqD", 10u, (uint64_t)0, "abc", 3u);
    CHECK(rpc(&e, fd, n) == 119);
    /* beyond capacity: refused by the provider before it mutates anything */
    n = mk_wstat_length(tx, 5, 10u, (uint64_t)SYNTH_SCRATCH_MAX + 1);
    CHECK(rpc(&e, fd, n) == 107 && err_text_is("No space left on device"));
    CHECK(e.sy.scratch_len == 3 && scratch_is(&e, fd, 10, "abc"));
    n = mk_wstat_length(tx, 6, 10u, 0x8000000000000000ull);
    CHECK(rpc(&e, fd, n) == 107 && err_text_is("No space left on device"));
    CHECK(e.sy.scratch_len == 3 && scratch_is(&e, fd, 10, "abc"));
    /* a valid shrink still works afterwards */
    n = mk_wstat_length(tx, 7, 10u, 1);
    CHECK(rpc(&e, fd, n) == 127 && e.sy.scratch_len == 1);
    CHECK(scratch_is(&e, fd, 10, "a"));
    close(fd);
    e9p_tcp_destroy(e.srv);
}

/* M001-R: Topen|OTRUNC (never sent by Linux, which uses the length-only
 * Twstat) and the Twstat path must leave scratch in the same state. */
static void test_trunc_paths_agree(void)
{
    env e;
    int fd, path;
    size_t n;
    env_open(&e, NULL);
    fd = dial(&e);
    CHECK(handshake(&e, fd, 8192) == 0);
    for (path = 0; path < 2; path++) {
        n = mk(tx, 110, 2, "wwhs", 1u, 10u + (uint32_t)path, 1, "scratch");
        CHECK(rpc(&e, fd, n) == 111);
        n = mk(tx, 112, 3, "wb", 10u + (uint32_t)path, 2); /* ORDWR */
        CHECK(rpc(&e, fd, n) == 113);
        n = mk(tx, 118, 4, "wqD", 10u + (uint32_t)path, (uint64_t)0, "abcdef", 6u);
        CHECK(rpc(&e, fd, n) == 119);
        CHECK(e.sy.scratch_len == 6 && scratch_is(&e, fd, 10u + (uint32_t)path, "abcdef"));
        if (path == 0) { /* Topen | OTRUNC on a second fid */
            n = mk(tx, 110, 5, "wwhs", 1u, 20u, 1, "scratch");
            CHECK(rpc(&e, fd, n) == 111);
            n = mk(tx, 112, 6, "wb", 20u, 0x12);
            CHECK(rpc(&e, fd, n) == 113);
            CHECK(e.sy.scratch_len == 0 && scratch_is(&e, fd, 20u, ""));
            CHECK(scratch_is(&e, fd, 10u, ""));
        } else { /* length-only Twstat */
            n = mk_wstat_length(tx, 7, 11u, 0);
            CHECK(rpc(&e, fd, n) == 127);
            CHECK(e.sy.scratch_len == 0 && scratch_is(&e, fd, 11u, ""));
        }
        n = mk(tx, 118, 8, "wqD", 10u + (uint32_t)path, (uint64_t)0, "xy", 2u);
        CHECK(rpc(&e, fd, n) == 119); /* both paths leave a usable file */
        CHECK(e.sy.scratch_len == 2);
    }
    close(fd);
    e9p_tcp_destroy(e.srv);
}

static void test_shutdown_releases_fids(void)
{
    env e;
    int fd;
    size_t n;
    env_open(&e, NULL);
    fd = dial(&e);
    CHECK(handshake(&e, fd, 8192) == 0);
    n = mk(tx, 110, 2, "wwhs", 1u, 10u, 1, "scratch");
    CHECK(rpc(&e, fd, n) == 111);
    n = mk(tx, 112, 3, "wb", 10u, 2);
    CHECK(rpc(&e, fd, n) == 113);
    e9p_tcp_destroy(e.srv);
    CHECK(e.sy.opens == 1 && e.sy.clunks == 1);
    close(fd);
}

/* ======================================================================
 * B03: setup window. Absolute budget from admission to the first Tattach.
 * ====================================================================== */

static long mono_ms(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (long)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

/* Pump until the server closes fd (EOF/RST). Data received is discarded.
 * Returns elapsed ms since `t0`, or -1 if still open after max_ms. */
static long wait_closed(env *e, int fd, long t0, int max_ms)
{
    uint8_t b[512];
    while (mono_ms() - t0 < max_ms) {
        struct pollfd p = {fd, POLLIN, 0};
        e9p_tcp_run_once(e->srv, 0);
        if (poll(&p, 1, 1) > 0) {
            ssize_t k = recv(fd, b, sizeof b, 0);
            if (k == 0 || (k < 0 && errno != EAGAIN && errno != EINTR))
                return mono_ms() - t0;
        }
    }
    return -1;
}

static void tweak_setup500(e9p_tcp_config *c)
{
    c->setup_timeout_ms = 500;
    c->frame_timeout_ms = 400;
}

/* A peer that connects and says nothing is closed at the deadline. */
static void test_setup_silent_peer(void)
{
    env e;
    int fd;
    long t0, el;
    e9p_tcp_stats st;
    env_open(&e, tweak_setup500);
    t0 = mono_ms();
    fd = dial(&e);
    el = wait_closed(&e, fd, t0, 3000);
    CHECK(el >= 500 && el < 1500); /* deadline 500 ms + <= TICK_MS + slack */
    e9p_tcp_stats_get(e.srv, &st);
    CHECK(st.setup_timeouts == 1 && st.timeouts == 1 && st.active == 0);
    close(fd);
    e9p_tcp_destroy(e.srv);
}

/* Version negotiated, then silence: the window is still running. */
static void test_setup_version_only_peer(void)
{
    env e;
    int fd;
    long t0, el;
    size_t n;
    e9p_tcp_stats st;
    env_open(&e, tweak_setup500);
    t0 = mono_ms();
    fd = dial(&e);
    n = mk(tx, 100, 0xffff, "ws", 8192u, "9P2000");
    CHECK(rpc(&e, fd, n) == 101);
    el = wait_closed(&e, fd, t0, 3000);
    CHECK(el >= 500 && el < 1500);
    e9p_tcp_stats_get(e.srv, &st);
    CHECK(st.setup_timeouts == 1 && st.active == 0);
    close(fd);
    e9p_tcp_destroy(e.srv);
}

/* Repeated Tversion never restarts the window. */
static void test_setup_repeated_version(void)
{
    env e;
    int fd, replies = 0;
    long t0, el = -1;
    size_t n;
    e9p_tcp_stats st;
    env_open(&e, tweak_setup500);
    t0 = mono_ms();
    fd = dial(&e);
    while (mono_ms() - t0 < 2500) {
        n = mk(tx, 100, 0xffff, "ws", 8192u, "9P2000");
        if (rpc(&e, fd, n) != 101)
            break;
        replies++;
        pump(&e, 100);
    }
    CHECK(replies >= 3); /* it was answered while the window ran */
    el = wait_closed(&e, fd, t0, 2500);
    CHECK(el >= 500 && el < 1500); /* not extended by the 100 ms cadence */
    e9p_tcp_stats_get(e.srv, &st);
    CHECK(st.setup_timeouts == 1 && st.renegotiations == 0);
    close(fd);
    e9p_tcp_destroy(e.srv);
}

static void tweak_setup_trickle(e9p_tcp_config *c)
{
    c->setup_timeout_ms = 1500;
    c->frame_timeout_ms = 1000;
}

/* Valid frames delivered slowly (each completes inside its frame timeout)
 * keep the frame timer happy forever but cannot extend the setup window. */
static void test_setup_trickled_input(void)
{
    env e;
    int fd, frames = 0;
    long t0, el;
    size_t n;
    e9p_tcp_stats st;
    env_open(&e, tweak_setup_trickle);
    t0 = mono_ms();
    fd = dial(&e);
    for (;;) {
        n = mk(tx, 100, 0xffff, "ws", 8192u, "9P2000");
        send_all(&e, fd, tx, 4);
        pump(&e, 400);
        send_all(&e, fd, tx + 4, n - 4);
        if (recv_frame(&e, fd, rx, sizeof rx, 1000) <= 0)
            break;
        frames++;
        if (mono_ms() - t0 > 4000)
            break;
    }
    el = mono_ms() - t0;
    CHECK(frames >= 2 && frames <= 4);
    CHECK(el >= 1500 && el < 2600);
    e9p_tcp_stats_get(e.srv, &st);
    CHECK(st.setup_timeouts == 1 && st.timeouts == 1); /* not a frame timeout */
    close(fd);
    e9p_tcp_destroy(e.srv);
}

/* Legitimate attach inside the window; then idle far beyond it. */
static void test_setup_attach_then_idle(void)
{
    env e;
    int fd;
    size_t n;
    e9p_tcp_stats st;
    env_open(&e, tweak_setup500);
    fd = dial(&e);
    CHECK(handshake(&e, fd, 8192) == 0);
    pump(&e, 1700); /* > 3 x setup window, > 4 x frame timeout */
    n = mk(tx, 124, 3, "w", 1u);
    CHECK(rpc(&e, fd, n) == 125);
    /* Also after the attach fid is clunked: the session is still established
     * (it did attach once) and idle is legitimate. */
    n = mk(tx, 120, 4, "w", 1u);
    CHECK(rpc(&e, fd, n) == 121);
    pump(&e, 1200);
    n = mk(tx, 110, 5, "wwh", 1u, 2u, 0); /* fid 1 is gone: an Rerror, alive */
    CHECK(rpc(&e, fd, n) == 107);
    e9p_tcp_stats_get(e.srv, &st);
    CHECK(st.setup_timeouts == 0 && st.timeouts == 0 && st.active == 1);
    close(fd);
    e9p_tcp_destroy(e.srv);
}

/* A Tversion on an established connection is a renegotiation: the session is
 * reset, and a fresh absolute window applies until the next Tattach. */
static void test_setup_renegotiation(void)
{
    env e;
    int fd;
    long t0, el;
    size_t n;
    e9p_tcp_stats st;
    env_open(&e, tweak_setup500);
    fd = dial(&e);
    CHECK(handshake(&e, fd, 8192) == 0);
    pump(&e, 700); /* past the original window: established, so alive */
    n = mk(tx, 100, 0xffff, "ws", 8192u, "9P2000");
    CHECK(rpc(&e, fd, n) == 101);
    e9p_tcp_stats_get(e.srv, &st);
    CHECK(st.renegotiations == 1);
    /* attach inside the new window restores the established state */
    n = mk(tx, 104, 1, "wwss", 1u, NOFID, "nobody", "");
    CHECK(rpc(&e, fd, n) == 105);
    pump(&e, 700);
    n = mk(tx, 124, 3, "w", 1u);
    CHECK(rpc(&e, fd, n) == 125);
    /* renegotiate and then stay silent: the new window is bounded too */
    n = mk(tx, 100, 0xffff, "ws", 8192u, "9P2000");
    t0 = mono_ms();
    CHECK(rpc(&e, fd, n) == 101);
    el = wait_closed(&e, fd, t0, 3000);
    CHECK(el >= 450 && el < 1500);
    e9p_tcp_stats_get(e.srv, &st);
    CHECK(st.setup_timeouts == 1 && st.renegotiations == 2);
    close(fd);
    e9p_tcp_destroy(e.srv);
}

/* A Tattach that arrives after the deadline is not answered: the connection
 * is closed before dispatch (the loop was not running when time ran out). */
static void test_setup_late_attach(void)
{
    env e;
    int fd;
    size_t n;
    uint8_t b[8];
    e9p_tcp_stats st;
    env_open(&e, tweak_setup500);
    fd = dial(&e);
    n = mk(tx, 100, 0xffff, "ws", 8192u, "9P2000");
    CHECK(rpc(&e, fd, n) == 101);
    usleep(650 * 1000); /* the server loop does not run: no sweep happens */
    n = mk(tx, 104, 1, "wwss", 1u, NOFID, "nobody", "");
    send_all(&e, fd, tx, n);
    CHECK(recv_n(&e, fd, b, 1, 1000) == 0); /* closed, no Rattach */
    e9p_tcp_stats_get(e.srv, &st);
    CHECK(st.setup_timeouts == 1 && st.active == 0);
    close(fd);
    e9p_tcp_destroy(e.srv);
}

static void tweak_setup_slot(e9p_tcp_config *c)
{
    c->max_conns = 1;
    c->max_waiting = 1;
    c->grace_ms = 3000;
    c->setup_timeout_ms = 500;
}

/* A silent peer cannot hold the only slot: it is reaped and the waiting
 * client is promoted well inside its grace period. */
static void test_setup_slot_recovery(void)
{
    env e;
    int a, b;
    long t0;
    e9p_tcp_stats st;
    env_open(&e, tweak_setup_slot);
    t0 = mono_ms();
    a = dial(&e); /* silent */
    b = dial(&e); /* waits for the slot */
    e9p_tcp_stats_get(e.srv, &st);
    CHECK(st.active == 1 && st.waiting == 1);
    CHECK(handshake(&e, b, 8192) == 0); /* only possible after a is reaped */
    CHECK(mono_ms() - t0 >= 500 && mono_ms() - t0 < 1800);
    e9p_tcp_stats_get(e.srv, &st);
    CHECK(st.setup_timeouts == 1 && st.rejected == 0 && st.active == 1);
    CHECK(wait_closed(&e, a, mono_ms(), 500) >= 0);
    close(a);
    close(b);
    e9p_tcp_destroy(e.srv);
}

static void tweak_setup_off(e9p_tcp_config *c)
{
    c->setup_timeout_ms = 0;
}

/* 0 disables the window (documented as unsafe for untrusted networks). */
static void test_setup_disabled(void)
{
    env e;
    int fd;
    e9p_tcp_stats st;
    env_open(&e, tweak_setup_off);
    fd = dial(&e);
    CHECK(wait_closed(&e, fd, mono_ms(), 1200) == -1);
    e9p_tcp_stats_get(e.srv, &st);
    CHECK(st.timeouts == 0 && st.active == 1);
    close(fd);
    e9p_tcp_destroy(e.srv);
}

/* Observability: the admission hook sees the phase and the time left. */
static e9p_tcp_phase g_seen_phase = (e9p_tcp_phase)99;
static uint32_t g_seen_left = 12345;
static e9p_admit watch_phase(void *user, const struct sockaddr *peer,
                             socklen_t pl, uint32_t waited,
                             const e9p_tcp_conn_info *act, unsigned n,
                             int *slot)
{
    (void)user; (void)peer; (void)pl; (void)waited; (void)slot;
    if (n) {
        g_seen_phase = act[0].phase;
        g_seen_left = act[0].setup_left_ms;
    }
    return E9P_ADMIT_HOLD;
}

static void tweak_phase(e9p_tcp_config *c)
{
    c->max_conns = 1;
    c->max_waiting = 1;
    c->grace_ms = 5000;
    c->setup_timeout_ms = 4000;
    c->admit = watch_phase;
}

static void test_setup_phases_visible(void)
{
    env e;
    int a, b;
    size_t n;
    env_open(&e, tweak_phase);
    a = dial(&e);
    b = dial(&e); /* waiter: makes the hook run every iteration */
    pump(&e, 20);
    CHECK(g_seen_phase == E9P_PHASE_NEW);
    CHECK(g_seen_left > 0 && g_seen_left <= 4000);
    n = mk(tx, 100, 0xffff, "ws", 8192u, "9P2000");
    CHECK(rpc(&e, a, n) == 101);
    pump(&e, 20);
    CHECK(g_seen_phase == E9P_PHASE_NEGOTIATED && g_seen_left > 0);
    n = mk(tx, 104, 1, "wwss", 1u, NOFID, "nobody", "");
    CHECK(rpc(&e, a, n) == 105);
    pump(&e, 20);
    CHECK(g_seen_phase == E9P_PHASE_ESTABLISHED && g_seen_left == 0);
    close(a);
    close(b);
    e9p_tcp_destroy(e.srv);
}

/* ======================================================================
 * C02: frame deadlines are enforced before dispatch.
 * ====================================================================== */

/* The tail of a frame arrives after its deadline while the server loop was
 * not running. It must be discarded, not dispatched. */
static void test_late_frame_not_dispatched(void)
{
    env e;
    int fd, pass;
    size_t n;
    uint8_t b[8];
    e9p_tcp_stats st;
    for (pass = 0; pass < 2; pass++) { /* 0: on time (control), 1: late */
        env_open(&e, NULL);            /* frame_timeout 400, setup 10 s */
        fd = dial(&e);
        CHECK(handshake(&e, fd, 8192) == 0);
        n = mk(tx, 110, 2, "wwhss", 1u, 10u, 2, "gpio", "led");
        CHECK(rpc(&e, fd, n) == 111);
        n = mk(tx, 112, 3, "wb", 10u, 1);
        CHECK(rpc(&e, fd, n) == 113);
        n = mk(tx, 118, 4, "wqD", 10u, (uint64_t)0, "1", 1u);
        send_all(&e, fd, tx, n - 1); /* all but the last byte */
        pump(&e, 10);
        CHECK(e.sy.writes == 0 && e.sy.led == 0);
        if (pass == 1)
            usleep(550 * 1000); /* > frame_timeout_ms, loop not running */
        send_all(&e, fd, tx + n - 1, 1);
        if (pass == 0) {
            CHECK(recv_frame(&e, fd, rx, sizeof rx, 2000) > 0 && rx[4] == 119);
            CHECK(e.sy.writes == 1 && e.sy.led == 1);
        } else {
            CHECK(recv_n(&e, fd, b, 1, 1000) == 0); /* closed, no Rwrite */
            CHECK(e.sy.writes == 0 && e.sy.led == 0); /* no side effect */
            e9p_tcp_stats_get(e.srv, &st);
            CHECK(st.timeouts == 1 && st.setup_timeouts == 0);
        }
        close(fd);
        e9p_tcp_destroy(e.srv);
    }
}

/* ======================================================================
 * C03: bounded accept work per loop iteration.
 * ====================================================================== */

static int dial_nb(env *e)
{
    struct sockaddr_in a;
    int fd = socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK, 0);
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET;
    a.sin_port = htons(e9p_tcp_port(e->srv));
    inet_pton(AF_INET, "127.0.0.1", &a.sin_addr);
    (void)connect(fd, (struct sockaddr *)&a, sizeof a); /* EINPROGRESS */
    return fd;
}

static void tweak_flood(e9p_tcp_config *c)
{
    c->max_conns = 2;
    c->max_waiting = 1;
    c->grace_ms = 60000;     /* nothing expires during the test */
    c->setup_timeout_ms = 0;
    c->frame_timeout_ms = 0;
}

static void test_accept_budget_fairness(void)
{
    enum { ROUNDS = 40, PER_ROUND = 8, MAXFD = ROUNDS * PER_ROUND };
    env e;
    int a, i, r, nfd = 0, fds[MAXFD];
    uint64_t prev = 0;
    long worst = 0, t;
    unsigned replies_in_one_round = 0, max_accept_work = 0;
    e9p_tcp_stats st;
    size_t n;
    env_open(&e, tweak_flood);
    a = dial(&e);
    CHECK(handshake(&e, a, 8192) == 0);
    e9p_tcp_stats_get(e.srv, &st);
    prev = st.accepted + st.rejected + st.waiting;
    for (r = 0; r < ROUNDS; r++) {
        unsigned work;
        for (i = 0; i < PER_ROUND; i++)
            fds[nfd++] = dial_nb(&e);
        usleep(2000); /* let the kernel finish the handshakes */
        /* An established session sends a request in the middle of the flood
         * and must get its reply from ONE loop iteration. */
        n = mk(tx, 124, 3, "w", 1u);
        send(a, tx, n, MSG_NOSIGNAL);
        usleep(1000);
        t = mono_ms();
        e9p_tcp_run_once(e.srv, 0);
        t = mono_ms() - t;
        if (t > worst)
            worst = t;
        {
            struct pollfd p = {a, POLLIN, 0};
            if (poll(&p, 1, 0) > 0 && recv(a, rx, sizeof rx, 0) > 4 &&
                rx[4] == 125)
                replies_in_one_round++;
        }
        e9p_tcp_stats_get(e.srv, &st);
        work = (unsigned)(st.accepted + st.rejected + st.waiting - prev);
        prev = st.accepted + st.rejected + st.waiting;
        if (work > max_accept_work)
            max_accept_work = work;
    }
    CHECK(max_accept_work <= (unsigned)E9P_TCP_ACCEPTS_PER_TURN);
    CHECK(max_accept_work >= 2); /* the flood really was being drained */
    CHECK(replies_in_one_round == ROUNDS);
    e9p_tcp_stats_get(e.srv, &st);
    CHECK(st.accept_budget_hits > 0);
    CHECK(worst < 100); /* measured worst iteration, ms (not a hard bound) */
    printf("  accept flood: %d rounds, worst iteration %ld ms, max accepts "
           "per iteration %u (budget %d), budget hits %llu\n",
           ROUNDS, worst, max_accept_work, E9P_TCP_ACCEPTS_PER_TURN,
           (unsigned long long)st.accept_budget_hits);
    for (i = 0; i < nfd; i++)
        close(fds[i]);
    close(a);
    e9p_tcp_destroy(e.srv);
}

/* Disconnected waiters are dropped even while the listener stays readable
 * (a flood used to skip the cleanup in every such round). */
static void tweak_waiters(e9p_tcp_config *c)
{
    c->max_conns = 1;
    c->max_waiting = 4;
    c->grace_ms = 60000;
    c->setup_timeout_ms = 0;
    c->frame_timeout_ms = 0;
}

static void test_dead_waiters_cleaned_under_flood(void)
{
    enum { ROUNDS = 12 };
    env e;
    int a, r, fds[ROUNDS], i;
    unsigned worst_waiting = 0;
    e9p_tcp_stats st;
    env_open(&e, tweak_waiters);
    a = dial(&e);
    CHECK(handshake(&e, a, 8192) == 0); /* holds the only slot */
    for (r = 0; r < ROUNDS; r++) {
        fds[r] = dial_nb(&e); /* keeps the listener readable every round */
        usleep(2000);
        if (r >= 2) { /* the connection from two rounds ago leaves */
            close(fds[r - 2]);
            fds[r - 2] = -1;
        }
        e9p_tcp_run_once(e.srv, 0);
        e9p_tcp_stats_get(e.srv, &st);
        if (r >= 4 && st.waiting > worst_waiting)
            worst_waiting = st.waiting;
    }
    CHECK(worst_waiting <= 3); /* never the full queue of dead peers */
    e9p_tcp_stats_get(e.srv, &st);
    CHECK(st.rejected == 0 || st.waiting <= 3);
    for (i = 0; i < ROUNDS; i++)
        if (fds[i] >= 0)
            close(fds[i]);
    close(a);
    e9p_tcp_destroy(e.srv);
}

/* ---- M002-G: diagnostic correlation in the -v log ---------------------- */
static FILE *idlog;
static void tweak_idlog(e9p_tcp_config *c)
{
    idlog = tmpfile();
    c->log = idlog;
    c->log_level = 1;
}

static int log_has(const char *needle)
{
    char line[512];
    rewind(idlog);
    /* (strstr): call the function, not the macro. glibc 2.43+ defines
     * strstr as a _Generic const-preserving macro, which clang rejects in
     * -std=c99 -pedantic -Werror (-Wc11-extensions). */
    while (fgets(line, sizeof line, idlog))
        if ((strstr)(line, needle))
            return 1;
    fseek(idlog, 0, SEEK_END);
    return 0;
}

/* A refused and an accepted Twrite are logged with tag, fid, offset and count
 * (and the reply's count); the written bytes never appear in the log. */
static void test_log_correlation(void)
{
    env e;
    int fd;
    size_t n;
    const char *marker = "PAYLOADMARKER-9f3a";
    env_open(&e, tweak_idlog);
    fd = dial(&e);
    CHECK(handshake(&e, fd, 8192) == 0);
    n = mk(tx, 110, 20, "wwhss", 1u, 2u, 2, "gpio", "led");
    CHECK(rpc(&e, fd, n) == 111);
    n = mk(tx, 112, 21, "wb", 2u, 1); /* OWRITE */
    CHECK(rpc(&e, fd, n) == 113);
    n = mk(tx, 118, 0x1234, "wqD", 2u, (uint64_t)0, "2\n", 2u);
    CHECK(rpc(&e, fd, n) == 107);
    n = mk(tx, 118, 0x1235, "wqD", 2u, (uint64_t)0x100000007ull, marker,
           (uint32_t)strlen(marker));
    CHECK(rpc(&e, fd, n) == 107);
    n = mk(tx, 118, 0x1236, "wqD", 2u, (uint64_t)0, "1\n", 2u);
    CHECK(rpc(&e, fd, n) == 119);
    pump(&e, 50);
    CHECK(log_has("T118 -> Rerror \"Invalid argument\" [tag=4660 fid=2 off=0 count=2]"));
    CHECK(log_has("T118 -> Rerror \"Invalid argument\" [tag=4661 fid=2 off=4294967303 count=18]"));
    CHECK(log_has("T118 -> R119 (11 bytes) [tag=4662 fid=2 off=0 count=2 rcount=2]"));
    CHECK(log_has("T112 -> R113 (24 bytes) [tag=21 fid=2]"));
    CHECK(log_has("T100 -> R101")); /* the Tversion line keeps its format */
    CHECK(log_has("Tversion msize=8192 -> Rversion msize="));
    CHECK(!log_has("PAYLOADMARKER"));
    CHECK(!log_has("9f3a"));
    close(fd);
    e9p_tcp_destroy(e.srv);
    fclose(idlog);
}

int main(void)
{
    test_basic_and_fragmentation();
    test_partial_send();
    test_disconnect_and_recovery();
    test_bad_framing_and_timeouts();
    test_fid_exhaustion();
    test_default_fids();
    test_stat_length();
    test_admission_reject_new();
    test_admission_hook_evicts_idle();
    test_concurrent_clients();
    test_truncate_wstat();
    test_empty_write();
    test_truncate_failure_preserves();
    test_trunc_paths_agree();
    test_shutdown_releases_fids();
    test_setup_silent_peer();
    test_setup_version_only_peer();
    test_setup_repeated_version();
    test_setup_trickled_input();
    test_setup_attach_then_idle();
    test_setup_renegotiation();
    test_setup_late_attach();
    test_setup_slot_recovery();
    test_setup_disabled();
    test_setup_phases_visible();
    test_late_frame_not_dispatched();
    test_accept_budget_fairness();
    test_dead_waiters_cleaned_under_flood();
    test_log_correlation();
    printf("test_tcp: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
