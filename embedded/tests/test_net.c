/* SPDX-License-Identifier: MIT */
/*
 * Connection engine tests (embedded/net/e9p_net.c) against a scripted fake
 * platform: fake sockets, fake clock, fake socket options. No ESP-IDF, no
 * real network. They check the policy the adapter relies on: deadlines and
 * their ordering, admission, back-pressure, work bounds, socket option
 * classification, resource release on every close path and survival of
 * hostile input. They do NOT show that lwIP behaves the same; that needs the
 * device.
 *
 * The requests are hand-built (frames.h). The semantics under test mirror
 * the POSIX transport regressions R3 (promotion clock) and R4 (send
 * deadline), see docs/transport.md sections 4 and 6.
 */
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "board/e9p_board.h"
#include "frames.h"
#include "net/e9p_net.h"

static int failures;
#define CHECK(c) do { if (!(c)) { failures++; \
    printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

/* ---- fake platform ----------------------------------------------------- */

#define NSOCK 16
#define BUFSZ 65536

typedef struct fsock {
    int used;        /* created by connect_peer */
    int accepted;    /* handed to the engine by accept() */
    int open;        /* accepted and not closed */
    int gone;        /* peer left (peer_alive == 0) */
    uint8_t in[BUFSZ];
    size_t in_len, in_off;
    int eof, reset;
    long send_budget;   /* -1 unlimited */
    int send_fail;
    size_t recv_chunk;  /* 0 unlimited */
    unsigned send_intr; /* next N send() calls return EINTR */
    uint8_t out[BUFSZ];
    size_t out_len;
    unsigned recv_calls, send_calls;
} fsock;

static struct world {
    uint64_t now;
    uint64_t clunk_adv;  /* time a provider clunk "takes" */
    uint64_t accept_adv; /* time each accept() call takes */
    uint64_t recv_adv;   /* time each recv() call takes */
    uint64_t send_adv;   /* time each send() call takes */
    uint64_t log_adv;    /* time a log line containing log_match takes */
    const char *log_match;
    fsock s[NSOCK];
    int pend[NSOCK];
    unsigned npend, accept_calls;
    int accept_fail;
    int setopt_rc[E9P_NET_OPT__COUNT];
    int getopt_rc[E9P_NET_OPT__COUNT];
    int optval[E9P_NET_OPT__COUNT];
    unsigned setopt_calls[E9P_NET_OPT__COUNT];
    unsigned closes;
    unsigned opens, clunks;
    char log[16384];
    size_t log_len;
} W;

static uint64_t f_now(void *u) { (void)u; return W.now; }

static int f_accept(void *u, int *fd, e9p_net_peer *peer, int *native)
{
    unsigned i;
    (void)u;
    W.accept_calls++;
    W.now += W.accept_adv;
    if (W.accept_fail) {
        *native = 23;
        return -1;
    }
    if (!W.npend)
        return 0;
    *fd = W.pend[0];
    for (i = 1; i < W.npend; i++)
        W.pend[i - 1] = W.pend[i];
    W.npend--;
    W.s[*fd].accepted = 1;
    W.s[*fd].open = 1;
    peer->addr[0] = 192; peer->addr[1] = 168; peer->addr[2] = 4;
    peer->addr[3] = (uint8_t)(10 + *fd);
    peer->port = (uint16_t)(40000 + *fd);
    return 1;
}

static long f_recv(void *u, int fd, void *buf, size_t len, int *native)
{
    fsock *s = &W.s[fd];
    size_t n;
    (void)u;
    *native = 0;
    s->recv_calls++;
    W.now += W.recv_adv;
    if (s->reset)
        return E9P_NET_FAIL;
    if (s->in_off >= s->in_len)
        return s->eof ? 0 : E9P_NET_AGAIN;
    n = s->in_len - s->in_off;
    if (n > len)
        n = len;
    if (s->recv_chunk && n > s->recv_chunk)
        n = s->recv_chunk;
    memcpy(buf, s->in + s->in_off, n);
    s->in_off += n;
    return (long)n;
}

static long f_send(void *u, int fd, const void *buf, size_t len, int *native)
{
    fsock *s = &W.s[fd];
    size_t n = len;
    (void)u;
    *native = 0;
    s->send_calls++;
    W.now += W.send_adv;
    if (s->send_intr) {
        s->send_intr--;
        return E9P_NET_INTR;
    }
    if (s->send_fail)
        return E9P_NET_FAIL;
    if (s->send_budget >= 0 && n > (size_t)s->send_budget)
        n = (size_t)s->send_budget;
    if (n == 0)
        return E9P_NET_AGAIN;
    if (s->send_budget >= 0)
        s->send_budget -= (long)n;
    memcpy(s->out + s->out_len, buf, n);
    s->out_len += n;
    return (long)n;
}

static int f_alive(void *u, int fd) { (void)u; return !W.s[fd].gone; }

static int f_setopt(void *u, int fd, e9p_net_opt o, int v, int *native)
{
    (void)u; (void)fd;
    *native = 0;
    W.setopt_calls[o]++;
    if (W.setopt_rc[o])
        return W.setopt_rc[o];
    W.optval[o] = v;
    return 0;
}

static int f_getopt(void *u, int fd, e9p_net_opt o, int *v)
{
    (void)u; (void)fd;
    if (W.getopt_rc[o])
        return W.getopt_rc[o];
    *v = W.optval[o];
    return 0;
}

static void f_close(void *u, int fd)
{
    (void)u;
    CHECK(W.s[fd].open); /* never closed twice, never closed unopened */
    W.s[fd].open = 0;
    W.closes++;
}

static void f_log(void *u, const char *fmt, va_list ap)
{
    int n;
    (void)u;
    if (W.log_len + 300 >= sizeof W.log)
        return;
    n = vsnprintf(W.log + W.log_len, 300, fmt, ap);
    if (W.log_match && n > 0 && strstr(W.log + W.log_len, W.log_match))
        W.now += W.log_adv; /* a slow log sink */
    if (n > 0)
        W.log_len += (size_t)n < 299 ? (size_t)n : 299;
    W.log[W.log_len++] = '\n';
    W.log[W.log_len] = 0;
}

/* ---- test provider ----------------------------------------------------- */

static const e9p_node tnodes[] = {
    {"/", E9P_DMDIR | 0555, 0, 0, 0},
    {"f", 0666, 0, 1, 0},
};
#define FLEN 3000u

static int32_t t_rd(void *ctx, const e9p_node *n, uint64_t off, uint8_t *buf,
                    uint32_t count)
{
    uint32_t i, k;
    (void)ctx; (void)n;
    if (off >= FLEN)
        return 0;
    k = FLEN - (uint32_t)off;
    if (k > count)
        k = count;
    for (i = 0; i < k; i++)
        buf[i] = (uint8_t)((off + i) * 7u);
    return (int32_t)k;
}
static int32_t t_wr(void *ctx, const e9p_node *n, uint64_t off,
                    const uint8_t *buf, uint32_t count)
{
    (void)ctx; (void)n; (void)off; (void)buf;
    return (int32_t)count;
}
static int32_t t_op(void *ctx, const e9p_node *n, uint8_t mode)
{
    (void)ctx; (void)n; (void)mode;
    W.opens++;
    return 0;
}
static void t_cl(void *ctx, const e9p_node *n)
{
    (void)ctx; (void)n;
    W.clunks++;
    W.now += W.clunk_adv; /* a slow clunk, to date what happens after it */
}
static uint64_t t_len(void *ctx, const e9p_node *n)
{
    (void)ctx;
    return n->app_id == 1 ? FLEN : 0;
}
static const e9p_provider tprov = {
    tnodes, 2, "e9p", t_rd, t_wr, t_op, t_cl, NULL, t_len,
};

/* ---- engine harness ---------------------------------------------------- */

static e9p_net eng;
static e9p_session sess;
static e9p_fid fids[64];
static uint8_t rxb[4096], txb[4096];
static e9p_net_config cfg;
static uint64_t g_origin = 1000; /* clock value at start; 0 is a legal origin */

static void base_cfg(e9p_net_config *c)
{
    memset(c, 0, sizeof *c);
    c->provider = &tprov;
    c->msize_max = 4096;
    c->max_fids = 64;
    c->max_waiting = 1;
    c->grace_ms = 3000;
    c->frame_timeout_ms = 5000;
    c->setup_timeout_ms = 10000;
    c->send_timeout_ms = 10000;
    c->keepalive_idle_s = 30;
    c->keepalive_intvl_s = 5;
    c->keepalive_cnt = 3;
    c->ops.now_ms = f_now;
    c->ops.accept = f_accept;
    c->ops.recv = f_recv;
    c->ops.send = f_send;
    c->ops.peer_alive = f_alive;
    c->ops.setopt = f_setopt;
    c->ops.getopt = f_getopt;
    c->ops.close = f_close;
    c->ops.log = f_log;
}

static e9p_net_mem mem(void)
{
    e9p_net_mem m;
    m.sess = &sess;
    m.fids = fids;
    m.rx = rxb;
    m.tx = txb;
    return m;
}

static void start_cfg(const e9p_net_config *c)
{
    e9p_net_mem m = mem();
    memset(&W, 0, sizeof W);
    W.now = g_origin;
    W.optval[E9P_NET_OPT_KEEPCNT] = 9; /* "platform defaults" */
    W.optval[E9P_NET_OPT_KEEPIDLE] = 7200;
    W.optval[E9P_NET_OPT_KEEPINTVL] = 75;
    cfg = *c;
    CHECK(e9p_net_init(&eng, &cfg, &m) == 0);
}

static void start(void)
{
    e9p_net_config c;
    base_cfg(&c);
    start_cfg(&c);
}

static int connect_peer(void)
{
    int i;
    for (i = 0; i < NSOCK; i++)
        if (!W.s[i].used) {
            memset(&W.s[i], 0, sizeof W.s[i]);
            W.s[i].used = 1;
            W.s[i].send_budget = -1;
            W.pend[W.npend++] = i;
            return i;
        }
    CHECK(0);
    return -1;
}

static void push(int fd, const void *p, size_t n)
{
    fsock *s = &W.s[fd];
    CHECK(s->in_len + n <= BUFSZ);
    memcpy(s->in + s->in_len, p, n);
    s->in_len += n;
}

static void pushf(int fd, const fb *f) { push(fd, f->b, f->n); }

static void step(void) { e9p_net_step(&eng); }

static void advance(uint64_t ms) { W.now += ms; }

static e9p_net_stats stats(void)
{
    e9p_net_stats st;
    e9p_net_stats_get(&eng, &st);
    return st;
}

/* Count and inspect complete reply frames written to a socket. */
static unsigned replies(int fd)
{
    size_t off = 0;
    unsigned n = 0;
    while (off + 7 <= W.s[fd].out_len) {
        uint32_t sz = rd32(W.s[fd].out + off);
        if (sz < 7 || off + sz > W.s[fd].out_len)
            break;
        off += sz;
        n++;
    }
    return n;
}

static const uint8_t *reply_at(int fd, unsigned idx)
{
    size_t off = 0;
    while (idx--)
        off += rd32(W.s[fd].out + off);
    return W.s[fd].out + off;
}

/* Admit `fd` and run the Tversion + Tattach exchange. */
static void establish(int fd)
{
    fb f;
    step(); /* accept + admit */
    t_version(&f, 8192);
    pushf(fd, &f);
    t_attach(&f, 1, 1);
    pushf(fd, &f);
    step();
}

static int log_has(const char *needle) { return strstr(W.log, needle) != NULL; }

/* ---- tests -------------------------------------------------------------- */

static void test_end_to_end_and_release(void)
{
    fb f;
    int fd;
    start();
    fd = connect_peer();
    establish(fd);
    CHECK(replies(fd) == 2);
    CHECK(reply_at(fd, 0)[4] == 101);
    CHECK(rd32(reply_at(fd, 0) + 7) == 4096); /* msize clamped to ours */
    CHECK(reply_at(fd, 1)[4] == 105);
    CHECK(e9p_net_phase_of_active(&eng) == E9P_NET_PHASE_ESTABLISHED);
    t_walk1(&f, 2, 1, 2, "f"); pushf(fd, &f);
    t_open(&f, 3, 2, 0); pushf(fd, &f);
    t_read(&f, 4, 2, 0, 2000); pushf(fd, &f);
    step();
    CHECK(replies(fd) == 5);
    CHECK(reply_at(fd, 4)[4] == 117 && rd32(reply_at(fd, 4) + 7) == 2000);
    CHECK(reply_at(fd, 4)[11 + 3] == (uint8_t)21); /* byte 3 = 3*7 */
    CHECK(W.opens == 1 && W.clunks == 0);
    /* peer closes with a fid open: the provider sees clunk */
    W.s[fd].eof = 1;
    step();
    CHECK(!W.s[fd].open);
    CHECK(W.clunks == 1);
    CHECK(e9p_session_fids_in_use(&sess) == 0);
    CHECK(stats().active == 0 && stats().closed == 1);
    CHECK(stats().bytes_queued == W.s[fd].out_len);
    CHECK(stats().peak_fids == 2); /* attach fid + walked fid */
}

static void test_byte_at_a_time(void)
{
    fb f;
    int fd;
    int i;
    start();
    fd = connect_peer();
    step();
    W.s[fd].recv_chunk = 1;
    t_version(&f, 4096); pushf(fd, &f);
    t_attach(&f, 1, 1); pushf(fd, &f);
    for (i = 0; i < 200; i++) {
        step();
        advance(1);
    }
    CHECK(replies(fd) == 2);
    CHECK(W.s[fd].open);
}

static void test_setup_window_is_absolute(void)
{
    fb f;
    int fd, k;
    e9p_net_stats st;
    /* silent peer: closed exactly at the window, not before */
    start();
    fd = connect_peer();
    step();
    advance(9999); step();
    CHECK(W.s[fd].open);
    advance(1); step();
    CHECK(!W.s[fd].open);
    st = stats();
    CHECK(st.timeouts == 1 && st.setup_timeouts == 1 && st.closed == 1);
    CHECK(log_has("setup deadline expired"));

    /* version-only peer, repeated Tversion every second: nothing extends it */
    start();
    fd = connect_peer();
    step();
    for (k = 0; k < 9; k++) {
        t_version(&f, 4096); pushf(fd, &f);
        step();
        advance(1000);
    }
    CHECK(W.s[fd].open);  /* t = 9000 */
    advance(999); step();
    CHECK(W.s[fd].open);  /* t = 9999 */
    advance(1); step();
    CHECK(!W.s[fd].open); /* t = 10000 */
    CHECK(stats().setup_timeouts == 1 && stats().renegotiations == 0);

    /* an attach completing after the deadline is not answered or executed */
    start();
    fd = connect_peer();
    step();
    t_version(&f, 4096); pushf(fd, &f);
    step();
    advance(9000);
    t_attach(&f, 1, 1); pushf(fd, &f);
    advance(1500); /* the loop was late: the frame is already past the window */
    step();
    CHECK(!W.s[fd].open);
    CHECK(replies(fd) == 1);       /* only the Rversion */
    CHECK(stats().frames == 1);    /* the attach never reached the core */
    CHECK(log_has("late frame T104 discarded before dispatch") ||
          log_has("setup deadline expired"));
}

static void test_frame_timeout_and_idle(void)
{
    fb f;
    int fd, k;
    start();
    fd = connect_peer();
    establish(fd);
    CHECK(W.s[fd].open);
    /* an established connection may be idle for hours */
    for (k = 0; k < 10; k++) {
        advance(3600000u);
        step();
    }
    CHECK(W.s[fd].open && stats().timeouts == 0);
    /* partial frame: judged from the first byte */
    t_read(&f, 9, 1, 0, 10);
    push(fd, f.b, 3);
    step();
    advance(4999); step();
    CHECK(W.s[fd].open);
    advance(1); step();
    CHECK(!W.s[fd].open);
    CHECK(stats().timeouts == 1 && stats().setup_timeouts == 0);
    CHECK(log_has("partial frame timed out"));
}

static void test_renegotiation(void)
{
    fb f;
    int fd;
    start();
    fd = connect_peer();
    establish(fd);
    advance(3600000u);
    step();
    CHECK(W.s[fd].open);
    /* a malformed Tversion (bad string length) answers Rerror, changes nothing */
    fb_begin(&f, 100, 0xffff);
    fb_u32(&f, 4096);
    fb_u16(&f, 200); /* claims 200 bytes of version string, supplies none */
    fb_end(&f);
    pushf(fd, &f);
    step();
    CHECK(W.s[fd].open && stats().renegotiations == 0);
    CHECK(e9p_net_phase_of_active(&eng) == E9P_NET_PHASE_ESTABLISHED);
    /* a valid one resets the session and re-arms a fresh window */
    t_version(&f, 4096); pushf(fd, &f);
    step();
    CHECK(stats().renegotiations == 1);
    CHECK(e9p_net_phase_of_active(&eng) == E9P_NET_PHASE_NEGOTIATED);
    advance(9999); step();
    CHECK(W.s[fd].open);
    advance(1); step();
    CHECK(!W.s[fd].open);
    CHECK(stats().setup_timeouts == 1);
}

static void test_backpressure_and_send_deadline(void)
{
    fb f;
    int fd;
    unsigned calls;
    size_t before;
    start();
    fd = connect_peer();
    establish(fd);
    t_walk1(&f, 2, 1, 2, "f"); pushf(fd, &f);
    t_open(&f, 3, 2, 0); pushf(fd, &f);
    step();
    W.s[fd].send_budget = 0;           /* the send buffer is full */
    t_read(&f, 4, 2, 0, 3000); pushf(fd, &f); /* reply: 3011 bytes */
    t_clunk(&f, 5, 2); pushf(fd, &f);         /* must wait */
    step();
    CHECK(replies(fd) == 4 && stats().partial_sends == 1);
    {
        e9p_net_wait w;
        e9p_net_wait_info(&eng, &w);
        CHECK(w.conn_want_write && w.timer_armed && w.conn_fd == fd);
    }
    calls = W.s[fd].recv_calls;
    advance(1000); step(); advance(1000); step();
    CHECK(W.s[fd].recv_calls == calls);       /* not read while a reply waits */
    CHECK(W.s[fd].in_off < W.s[fd].in_len);   /* the clunk is still unread */
    CHECK(W.clunks == 0);
    /* partial progress restarts the send clock */
    W.s[fd].send_budget = 100;
    advance(7000); step();                     /* t_progress here */
    CHECK(W.s[fd].open);
    advance(9999); step();
    CHECK(W.s[fd].open);
    advance(1); step();                        /* exactly send_timeout */
    CHECK(!W.s[fd].open);
    CHECK(stats().timeouts == 1 && log_has("reply not draining"));
    CHECK(W.clunks == 1);                      /* closed: fid released */

    /* draining: the queued clunk is processed once the reply is out */
    start();
    fd = connect_peer();
    establish(fd);
    t_walk1(&f, 2, 1, 2, "f"); pushf(fd, &f);
    t_open(&f, 3, 2, 0); pushf(fd, &f);
    step();
    W.s[fd].send_budget = 0;
    t_read(&f, 4, 2, 0, 3000); pushf(fd, &f);
    t_clunk(&f, 5, 2); pushf(fd, &f);
    step();
    before = W.s[fd].out_len;
    W.s[fd].send_budget = 1000;
    step();
    CHECK(W.s[fd].out_len == before + 1000);
    W.s[fd].send_budget = -1;
    step();
    CHECK(replies(fd) == 6);
    CHECK(W.clunks == 1 && W.s[fd].open);
}

static void test_r4_late_poll_cannot_be_rescued(void)
{
    fb f;
    int fd;
    size_t out;
    start();
    fd = connect_peer();
    establish(fd);
    t_walk1(&f, 2, 1, 2, "f"); pushf(fd, &f);
    t_open(&f, 3, 2, 0); pushf(fd, &f);
    step();
    W.s[fd].send_budget = 0;
    t_read(&f, 4, 2, 0, 3000); pushf(fd, &f);
    step();
    out = W.s[fd].out_len;
    advance(10000);                 /* the wait slept past the deadline ... */
    W.s[fd].send_budget = -1;       /* ... and the socket became writable */
    step();
    CHECK(!W.s[fd].open);           /* the late write is NOT performed */
    CHECK(W.s[fd].out_len == out);
    CHECK(stats().timeouts == 1);

    /* simultaneous setup and send deadlines: judged once, counted once */
    start();
    fd = connect_peer();
    step();
    W.s[fd].send_budget = 0;
    t_version(&f, 4096); pushf(fd, &f);
    step();                          /* Rversion queued at t0 */
    advance(10000);
    W.s[fd].send_budget = -1;
    step();
    CHECK(!W.s[fd].open);
    CHECK(stats().timeouts == 1 && stats().setup_timeouts == 1);
    CHECK(W.s[fd].out_len == 0);

    /* an established connection has no setup window: send deadline alone */
    start();
    fd = connect_peer();
    establish(fd);
    W.s[fd].send_budget = 0;
    t_walk1(&f, 2, 1, 2, "f"); pushf(fd, &f);
    step();
    advance(10000);
    step();
    CHECK(!W.s[fd].open);
    CHECK(stats().timeouts == 1 && stats().setup_timeouts == 0);
}

static void test_send_progress_dated_after_callback(void)
{
    fb f;
    int fd;
    start();
    fd = connect_peer();
    establish(fd);
    t_walk1(&f, 2, 1, 2, "f"); pushf(fd, &f);
    t_open(&f, 3, 2, 0); pushf(fd, &f);
    step();
    /* a request is received, the provider is slow, the reply is queued
     * afterwards and cannot be sent: the budget starts at queueing time */
    W.s[fd].send_budget = 0;
    t_clunk(&f, 4, 2); pushf(fd, &f);
    W.clunk_adv = 4000;              /* clunk callback takes 4 s */
    step();
    CHECK(W.s[fd].open);
    advance(5999); step();
    CHECK(W.s[fd].open);             /* 4000 + 5999 < 10000 after queueing */
    advance(1); step();
    CHECK(W.s[fd].open);             /* 6000 since queueing: still fine */
    advance(4000); step();
    CHECK(!W.s[fd].open);
}

/* Time passing INSIDE a step, between the start-of-step sweep and the work
 * that follows it (a slow accept, a slow recv). */
static void test_deadlines_crossed_inside_a_step(void)
{
    fb f;
    int fd;
    size_t out;
    /* the send deadline passes during accept(), before the write */
    start();
    fd = connect_peer();
    establish(fd);
    t_walk1(&f, 2, 1, 2, "f"); pushf(fd, &f);
    t_open(&f, 3, 2, 0); pushf(fd, &f);
    step();
    W.s[fd].send_budget = 0;
    t_read(&f, 4, 2, 0, 3000); pushf(fd, &f);
    step();
    out = W.s[fd].out_len;
    advance(9990);
    step();
    CHECK(W.s[fd].open);
    W.accept_adv = 20;
    W.s[fd].send_budget = -1;
    step();
    CHECK(!W.s[fd].open);
    CHECK(W.s[fd].out_len == out);
    CHECK(stats().timeouts == 1);

    /* the setup deadline passes while the last bytes of a frame are read:
     * the frame is complete but late, so it must not be dispatched */
    start();
    fd = connect_peer();
    step();
    t_version(&f, 4096); pushf(fd, &f);
    step();
    advance(9990);
    t_attach(&f, 1, 1); pushf(fd, &f);
    W.recv_adv = 20;
    step();
    CHECK(!W.s[fd].open);
    CHECK(replies(fd) == 1 && stats().frames == 1);
    CHECK(log_has("late frame T104 discarded before dispatch"));
    CHECK(stats().setup_timeouts == 1);

    /* same for the frame deadline of an established connection */
    start();
    fd = connect_peer();
    establish(fd);
    t_walk1(&f, 2, 1, 2, "f");
    push(fd, f.b, 5);
    step();
    advance(4990);
    push(fd, f.b + 5, f.n - 5);
    W.recv_adv = 20;
    step();
    CHECK(!W.s[fd].open);
    CHECK(replies(fd) == 2 && stats().frames == 2);
    CHECK(log_has("late frame T110 discarded before dispatch"));
}

/* R4 on the embedded engine: every send() is preceded by a judgement of every
 * deadline with a fresh clock. Counterexample found in the M003-A review: with
 * per-request logging a slow log sink moved the clock past the setup window
 * between the check and the first send, and 19 bytes (an Rversion) went out
 * after the deadline. */
static void test_admission_and_grace(void);
static void test_r4_every_send_is_judged(void)
{
    e9p_net_config c;
    fb f;
    int fd;
    unsigned sends;

    /* 1. the reviewer's case: a log callback crosses the setup deadline */
    base_cfg(&c);
    c.log_level = 1;
    start_cfg(&c);
    W.log_match = "Tversion";
    W.log_adv = 1;
    fd = connect_peer();
    step();
    advance(9999);
    t_version(&f, 4096); pushf(fd, &f);
    step();
    CHECK(W.s[fd].out_len == 0);              /* not one byte after the window */
    CHECK(!W.s[fd].open);
    CHECK(stats().timeouts == 1 && stats().setup_timeouts == 1);
    CHECK(stats().bytes_queued == 0);
    CHECK(log_has("setup deadline expired"));

    /* 2. the same without the log: the reply goes out (control) */
    base_cfg(&c);
    c.log_level = 1;
    start_cfg(&c);
    fd = connect_peer();
    step();
    advance(9990);
    t_version(&f, 4096); pushf(fd, &f);
    step();
    CHECK(W.s[fd].open && replies(fd) == 1 && stats().timeouts == 0);

    /* 3. EINTR: the interrupted send takes time, the retry must not write */
    start();
    fd = connect_peer();
    step();
    advance(9999);
    W.s[fd].send_intr = 1;
    W.send_adv = 2;
    t_version(&f, 4096); pushf(fd, &f);
    sends = W.s[fd].send_calls;
    step();
    CHECK(W.s[fd].send_calls == sends + 1);   /* only the interrupted call */
    CHECK(W.s[fd].out_len == 0 && !W.s[fd].open);
    CHECK(stats().timeouts == 1 && stats().setup_timeouts == 1);

    /* 4. partial progress: the first send takes 1 ms and crosses the window;
     * the remainder must not be written; exactly one timeout, reason setup */
    start();
    fd = connect_peer();
    step();
    advance(9999);
    W.s[fd].send_budget = 5;
    W.send_adv = 1;
    t_version(&f, 4096); pushf(fd, &f);
    sends = W.s[fd].send_calls;
    step();
    CHECK(W.s[fd].send_calls == sends + 1);
    CHECK(W.s[fd].out_len == 5);              /* what was already queued */
    CHECK(!W.s[fd].open);
    CHECK(stats().timeouts == 1 && stats().setup_timeouts == 1 &&
          stats().closed == 1);
    CHECK(stats().bytes_queued == 5);

    /* 5. partial progress that does NOT cross anything keeps going */
    start();
    fd = connect_peer();
    step();
    W.s[fd].send_budget = 5;
    t_version(&f, 4096); pushf(fd, &f);
    step();
    CHECK(W.s[fd].open && W.s[fd].out_len == 5 && stats().partial_sends == 1);
    W.s[fd].send_budget = -1;
    step();
    CHECK(replies(fd) == 1 && W.s[fd].open && stats().timeouts == 0);

    /* 6. a failing send is reported as a send error, not as a deadline */
    start();
    fd = connect_peer();
    step();
    W.s[fd].send_fail = 1;
    t_version(&f, 4096); pushf(fd, &f);
    step();
    CHECK(!W.s[fd].open && stats().timeouts == 0);
    CHECK(log_has("(send error)"));
}

/* A frame in progress must be recognised even when the clock origin is 0. */
static void test_clock_origin_zero(void)
{
    uint64_t keep = g_origin;
    int fd;
    g_origin = 0;
    /* the first byte of a frame is seen at exactly t = 0 */
    start();
    fd = connect_peer();
    step();
    push(fd, "\x13\x00\x00", 3);
    step();
    advance(4999); step();
    CHECK(W.s[fd].open);
    advance(1); step();
    CHECK(!W.s[fd].open);
    CHECK(stats().timeouts == 1 && stats().setup_timeouts == 0);
    CHECK(log_has("partial frame timed out"));
    test_setup_window_is_absolute();
    test_frame_timeout_and_idle();
    test_renegotiation();
    test_backpressure_and_send_deadline();
    test_r4_late_poll_cannot_be_rescued();
    test_admission_and_grace();
    g_origin = keep;
}

/* The waiting connection must never make the adapter spin: the engine does
 * not read it, reports it by presence only, keeps a timer armed so it is
 * probed on every tick, and still drops it when the peer leaves. */
static void test_waiter_is_probed_not_selected(void)
{
    int a, b;
    fb f;
    e9p_net_wait w;
    start();
    a = connect_peer();
    establish(a);
    b = connect_peer();
    t_version(&f, 4096);
    pushf(b, &f);                 /* queued Tversion: the socket stays readable */
    step();
    e9p_net_wait_info(&eng, &w);
    CHECK(w.waiter_present && w.timer_armed);
    CHECK(W.s[b].recv_calls == 0);   /* the engine never reads a waiter */
    advance(100); step(); advance(100); step();
    CHECK(W.s[b].recv_calls == 0 && W.s[b].open);
    W.s[b].gone = 1;
    advance(100); step();
    CHECK(!W.s[b].open);
    e9p_net_wait_info(&eng, &w);
    CHECK(!w.waiter_present);
}

static void test_admission_and_grace(void)
{
    int a, b, c, d;
    e9p_net_stats st;
    start();
    a = connect_peer();
    establish(a);
    b = connect_peer();
    step();
    st = stats();
    CHECK(st.active == 1 && st.waiting == 1);
    c = connect_peer();
    step();
    CHECK(!W.s[c].open && stats().rejected == 1);     /* table + queue full */
    CHECK(W.s[a].open && W.s[b].open);
    advance(2999); step();
    CHECK(W.s[b].open);
    advance(1); step();
    CHECK(!W.s[b].open && stats().rejected == 2);     /* grace expired */
    CHECK(W.s[a].open);                               /* first unaffected */
    CHECK(e9p_net_phase_of_active(&eng) == E9P_NET_PHASE_ESTABLISHED);
    /* a waiter whose peer left is dropped without counting a rejection */
    d = connect_peer();
    step();
    CHECK(stats().waiting == 1);
    W.s[d].gone = 1;
    step();
    CHECK(!W.s[d].open && stats().waiting == 0 && stats().rejected == 2);
}

static void test_free_slot_beats_expired_grace_and_r3_clock(void)
{
    int a, b;
    fb f;
    start();
    W.clunk_adv = 2000;
    a = connect_peer();
    establish(a);
    t_walk1(&f, 2, 1, 2, "f"); pushf(a, &f);
    t_open(&f, 3, 2, 0); pushf(a, &f);
    step();
    advance(1000);
    b = connect_peer();
    step();                       /* B queued at T-... */
    CHECK(stats().waiting == 1);
    advance(900); step();         /* B has waited 900 ms */
    W.s[a].eof = 1;
    advance(1000);
    {
        uint64_t t_close;
        step();                   /* A closes; its clunk takes 2000 ms */
        t_close = W.now;
        CHECK(!W.s[a].open && W.clunks == 1);
        /* B waited 900 + 1000 + 2000 > grace, but a free slot has priority */
        CHECK(W.s[b].open && stats().active == 1 && stats().rejected == 0);
        CHECK(e9p_net_phase_of_active(&eng) == E9P_NET_PHASE_NEW);
        /* R3: B's window started when it was promoted (after the clunk),
         * not before it: it must survive until t_close + 10000 */
        W.now = t_close + 9999; step();
        CHECK(W.s[b].open);
        W.now = t_close + 10000; step();
        CHECK(!W.s[b].open && stats().setup_timeouts == 1);
    }
}

static void test_sockopts(void)
{
    e9p_net_config c;
    e9p_net_sockopt_report r;
    int fd;
    /* default: everything in force and read back */
    start();
    fd = connect_peer();
    step();
    CHECK(W.s[fd].open && stats().accepted == 1);
    CHECK(e9p_net_sockopts_last(&eng, &r) == 0);
    CHECK(r.nodelay == 1 && r.keepalive == 1 && r.keepidle_s == 30 &&
          r.keepintvl_s == 5 && r.keepcnt == 3);
    CHECK(r.required_failed == 0 && !r.degraded && !r.refused);
    CHECK(W.optval[E9P_NET_OPT_NODELAY] == 1);

    /* a REQUIRED option that is not available refuses the connection */
    start();
    W.setopt_rc[E9P_NET_OPT_KEEPCNT] = E9P_NET_NOTSUP;
    fd = connect_peer();
    step();
    CHECK(!W.s[fd].open && stats().accepted == 0);
    CHECK(stats().sockopt_required_failed == 1 && stats().sockopt_refused == 1 &&
          stats().rejected == 1);
    CHECK(e9p_net_sockopts_last(&eng, &r) == 0 && r.refused && r.degraded);
    CHECK(r.keepcnt == 9); /* the report shows what is really in force */

    /* opt-in degraded mode serves it, counted and logged */
    base_cfg(&c);
    c.allow_degraded_sockopts = 1;
    start_cfg(&c);
    W.setopt_rc[E9P_NET_OPT_KEEPINTVL] = E9P_NET_FAIL;
    fd = connect_peer();
    step();
    CHECK(W.s[fd].open && stats().accepted == 1 && stats().sockopt_degraded == 1);
    CHECK(e9p_net_sockopts_last(&eng, &r) == 0 && r.degraded && !r.refused);
    CHECK(r.keepintvl_s == 75 && r.keepidle_s == 30);
    CHECK(log_has("DEGRADED"));

    /* an OPTIONAL option failing only counts */
    start();
    W.setopt_rc[E9P_NET_OPT_NODELAY] = E9P_NET_NOTSUP;
    fd = connect_peer();
    step();
    CHECK(W.s[fd].open && stats().sockopt_optional_failed == 1 &&
          stats().sockopt_refused == 0 && stats().sockopt_degraded == 0);

    /* read-back failures are diagnostics, never a refusal */
    start();
    W.getopt_rc[E9P_NET_OPT_KEEPIDLE] = E9P_NET_FAIL;
    fd = connect_peer();
    step();
    CHECK(W.s[fd].open && stats().sockopt_readback_failed == 1);
    CHECK(e9p_net_sockopts_last(&eng, &r) == 0 && r.keepidle_s == -1);

    /* keepalive not configured: nothing REQUIRED, nothing asked */
    base_cfg(&c);
    c.keepalive_idle_s = 0;
    start_cfg(&c);
    W.setopt_rc[E9P_NET_OPT_KEEPIDLE] = E9P_NET_NOTSUP;
    fd = connect_peer();
    step();
    CHECK(W.s[fd].open && W.setopt_calls[E9P_NET_OPT_KEEPALIVE] == 0 &&
          W.setopt_calls[E9P_NET_OPT_KEEPIDLE] == 0);
}

static void test_accept_error_pause(void)
{
    int a, b;
    fb f;
    start();
    a = connect_peer();
    establish(a);
    CHECK(W.accept_calls >= 1);
    W.accept_fail = 1;
    {
        unsigned before = W.accept_calls;
        e9p_net_wait w;
        step();
        CHECK(W.accept_calls == before + 1 && stats().accept_errors == 1);
        e9p_net_wait_info(&eng, &w);
        CHECK(w.listener_paused && w.timer_armed);
        /* the established session keeps working while the listener rests */
        t_walk1(&f, 2, 1, 2, "f"); pushf(a, &f);
        advance(50); step();
        CHECK(W.accept_calls == before + 1);
        CHECK(replies(a) == 3);
        advance(50); W.accept_fail = 0;
        b = connect_peer();
        step();
        CHECK(W.accept_calls > before + 1);
        CHECK(stats().waiting == 1 && W.s[b].open);
    }
}

static void test_bad_frame_sizes_close(void)
{
    static const uint8_t over[4] = {0x01, 0x10, 0, 0};   /* 4097 > msize */
    static const uint8_t tiny[4] = {0x06, 0, 0, 0};      /* 6 < header   */
    static const uint8_t huge[4] = {0xff, 0xff, 0xff, 0xff};
    const uint8_t *cases[3];
    int i, fd;
    cases[0] = over; cases[1] = tiny; cases[2] = huge;
    for (i = 0; i < 3; i++) {
        start();
        fd = connect_peer();
        step();
        push(fd, cases[i], 4);
        step();
        CHECK(!W.s[fd].open);
        CHECK(stats().drops == 1 && stats().closed == 1);
        CHECK(log_has("bad frame size"));
    }
    /* once msize is negotiated the bound is the negotiated value */
    {
        fb f;
        start();
        fd = connect_peer();
        step();
        t_version(&f, 512); pushf(fd, &f);
        step();
        CHECK(rd32(reply_at(fd, 0) + 7) == 512);
        push(fd, over, 4); /* 4097 > 512 */
        step();
        CHECK(!W.s[fd].open);
    }
}

static void test_every_close_path_releases_fids(void)
{
    static const char *name[] = {"eof", "reset", "send error", "frame timeout",
                                 "setup", "shutdown"};
    fb f;
    int fd, k;
    for (k = 0; k < 6; k++) {
        start();
        fd = connect_peer();
        establish(fd);
        t_walk1(&f, 2, 1, 2, "f"); pushf(fd, &f);
        t_open(&f, 3, 2, 0); pushf(fd, &f);
        step();
        CHECK(W.opens == 1);
        switch (k) {
        case 0: W.s[fd].eof = 1; step(); break;
        case 1: W.s[fd].reset = 1; step(); break;
        case 2:
            W.s[fd].send_fail = 1;
            t_clunk(&f, 4, 99); pushf(fd, &f);
            step();
            break;
        case 3: push(fd, f.b, 2); step(); advance(5000); step(); break;
        case 4:
            /* re-arm the setup window with a Tversion, then go silent */
            t_version(&f, 4096); pushf(fd, &f);
            step();
            advance(10000); step();
            break;
        default: e9p_net_shutdown(&eng); break;
        }
        if (!(W.clunks == 1 && !W.s[fd].open &&
              e9p_session_fids_in_use(&sess) == 0 && stats().active == 0))
            printf("  close path '%s' did not release\n", name[k]);
        CHECK(W.clunks == 1 || k == 4); /* k == 4: Tversion's own reset ran it */
        CHECK(!W.s[fd].open);
        CHECK(e9p_session_fids_in_use(&sess) == 0);
        CHECK(stats().active == 0);
    }
}

static void test_work_bounds(void)
{
    fb f;
    int a, i;
    uint64_t frames0;
    unsigned before;
    start();
    for (i = 0; i < 10; i++)
        connect_peer();
    step();
    CHECK(W.accept_calls == E9P_NET_ACCEPTS_PER_TURN);
    CHECK(stats().accepted == 1 && stats().waiting == 1 &&
          stats().rejected == 2 && stats().accept_budget_hits == 1);
    CHECK(W.npend == 6);                    /* the rest waits in the backlog */
    start();
    a = connect_peer();
    establish(a);
    frames0 = stats().frames;
    for (i = 0; i < 40; i++) {
        t_clunk(&f, (uint16_t)(10 + i), 77); /* unknown fid: Rerror, cheap */
        pushf(a, &f);
    }
    before = W.s[a].recv_calls;
    step();
    CHECK(stats().frames - frames0 == E9P_NET_FRAMES_PER_TURN);
    CHECK(W.s[a].recv_calls - before <= 2u * E9P_NET_FRAMES_PER_TURN + 2u);
    step();
    CHECK(stats().frames - frames0 == 2u * E9P_NET_FRAMES_PER_TURN);
}

static void test_init_validation(void)
{
    e9p_net_config c;
    e9p_net_mem m = mem();
    static const e9p_node badtree[] = {
        {"/", E9P_DMDIR | 0555, 0, 0, 0},
        {"a/b", 0444, 0, 1, 0},
    };
    static const e9p_provider bad = {badtree, 2, "e9p", NULL, NULL, NULL, NULL,
                                     NULL, NULL};
    base_cfg(&c);
    CHECK(e9p_net_init(&eng, &c, &m) == 0);
    CHECK(e9p_net_init(NULL, &c, &m) == -1);
    CHECK(e9p_net_init(&eng, NULL, &m) == -1);
    CHECK(e9p_net_init(&eng, &c, NULL) == -1);
    { e9p_net_mem x = m; x.rx = NULL; CHECK(e9p_net_init(&eng, &c, &x) == -1); }
    { e9p_net_config x = c; x.ops.recv = NULL; CHECK(e9p_net_init(&eng, &x, &m) == -1); }
    { e9p_net_config x = c; x.ops.now_ms = NULL; CHECK(e9p_net_init(&eng, &x, &m) == -1); }
    { e9p_net_config x = c; x.provider = NULL; CHECK(e9p_net_init(&eng, &x, &m) == -1); }
    { e9p_net_config x = c; x.msize_max = 255; CHECK(e9p_net_init(&eng, &x, &m) == -1); }
    { e9p_net_config x = c; x.max_fids = 0; CHECK(e9p_net_init(&eng, &x, &m) == -1); }
    { e9p_net_config x = c; x.max_waiting = 2; CHECK(e9p_net_init(&eng, &x, &m) == -1); }
    { e9p_net_config x = c; x.keepalive_idle_s = 0x80000000u; CHECK(e9p_net_init(&eng, &x, &m) == -1); }
    { e9p_net_config x = c; x.keepalive_cnt = 0xffffffffu; CHECK(e9p_net_init(&eng, &x, &m) == -1); }
    { e9p_net_config x = c; x.provider = &bad; CHECK(e9p_net_init(&eng, &x, &m) == -2); }
    e9p_net_step(NULL); /* tolerated */
}

/* Hostile input: random garbage, mutated valid scripts, random chunking,
 * random clock jumps and send budgets. Invariants are checked after every
 * step; ASan/UBSan (make SAN=1) catch memory errors. */
static uint32_t rng_s = 0x1234abcdu;
static uint32_t rnd(void)
{
    rng_s ^= rng_s << 13;
    rng_s ^= rng_s >> 17;
    rng_s ^= rng_s << 5;
    return rng_s;
}

static void invariants(void)
{
    e9p_net_stats st = stats();
    CHECK(st.active <= 1 && st.waiting <= 1);
    CHECK(eng.conn.rx_have <= eng.conn.rx_need && eng.conn.rx_need <= 4096);
    CHECK(eng.conn.tx_off <= eng.conn.tx_len && eng.conn.tx_len <= 4096);
    CHECK(e9p_session_fids_in_use(&sess) <= 64);
    CHECK((st.active == 1) == (eng.conn.fd >= 0));
}

static void test_hostile_input(void)
{
    int iter;
    for (iter = 0; iter < 400; iter++) {
        fb f, g;
        uint8_t script[2048];
        size_t sl = 0;
        int fd, fd2 = -1, s;
        unsigned i;
        start();
        t_version(&f, 4096);       memcpy(script + sl, f.b, f.n); sl += f.n;
        t_attach(&f, 1, 1);        memcpy(script + sl, f.b, f.n); sl += f.n;
        t_walk1(&f, 2, 1, 2, "f"); memcpy(script + sl, f.b, f.n); sl += f.n;
        t_open(&f, 3, 2, 2);       memcpy(script + sl, f.b, f.n); sl += f.n;
        t_write(&g, 4, 2, 0, "abc", 3); memcpy(script + sl, g.b, g.n); sl += g.n;
        t_read(&f, 5, 2, 0, 3000); memcpy(script + sl, f.b, f.n); sl += f.n;
        t_walk2(&f, 6, 1, 3, "f", "x"); memcpy(script + sl, f.b, f.n); sl += f.n;
        t_clunk(&f, 7, 2);         memcpy(script + sl, f.b, f.n); sl += f.n;
        fd = connect_peer();
        if (rnd() % 3 == 0)
            fd2 = connect_peer();
        for (i = 0; i < rnd() % 12; i++)
            script[rnd() % sl] = (uint8_t)rnd();   /* mutate */
        if (rnd() % 4 == 0)
            sl = rnd() % sl;                       /* truncate */
        if (rnd() % 5 == 0)
            for (i = 0; i < sl; i++)
                script[i] = (uint8_t)rnd();        /* pure noise */
        push(fd, script, sl);
        W.s[fd].recv_chunk = 1 + rnd() % 64;
        for (s = 0; s < 60; s++) {
            switch (rnd() % 6) {
            case 0: W.s[fd].send_budget = 0; break;
            case 1: W.s[fd].send_budget = (long)(rnd() % 500); break;
            case 2: W.s[fd].send_budget = -1; break;
            case 3: advance(rnd() % 4000); break;
            case 4: if (rnd() % 8 == 0) W.s[fd].eof = 1; break;
            default: advance(rnd() % 50); break;
            }
            if (fd2 >= 0 && rnd() % 10 == 0)
                W.s[fd2].gone = 1;
            step();
            invariants();
        }
        e9p_net_shutdown(&eng);
        CHECK(e9p_session_fids_in_use(&sess) == 0);
        CHECK(stats().active == 0 && stats().waiting == 0);
        for (i = 0; i < NSOCK; i++)
            CHECK(!W.s[i].open); /* nothing leaked */
        CHECK(W.opens == W.clunks); /* every open was balanced by a clunk */
    }
}

int main(void)
{
    test_end_to_end_and_release();
    test_byte_at_a_time();
    test_setup_window_is_absolute();
    test_frame_timeout_and_idle();
    test_renegotiation();
    test_backpressure_and_send_deadline();
    test_r4_late_poll_cannot_be_rescued();
    test_send_progress_dated_after_callback();
    test_deadlines_crossed_inside_a_step();
    test_r4_every_send_is_judged();
    test_waiter_is_probed_not_selected();
    test_admission_and_grace();
    test_free_slot_beats_expired_grace_and_r3_clock();
    test_sockopts();
    test_accept_error_pause();
    test_bad_frame_sizes_close();
    test_every_close_path_releases_fids();
    test_work_bounds();
    test_init_validation();
    test_clock_origin_zero();
    test_hostile_input();
    if (failures) {
        printf("test_net: %d FAILED\n", failures);
        return 1;
    }
    printf("test_net: all passed\n");
    return 0;
}
