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
    test_shutdown_releases_fids();
    printf("test_tcp: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
