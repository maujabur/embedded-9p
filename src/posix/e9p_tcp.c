/* SPDX-License-Identifier: MIT */
/* POSIX TCP transport for the 9P core. See include/e9p/e9p_tcp.h. */
#define _GNU_SOURCE

#include "e9p/e9p_tcp.h"

#include <arpa/inet.h>
#include <errno.h>
#include <limits.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define FRAMES_PER_TURN 16 /* fairness: frames served per connection per wake */
#define TICK_MS 100        /* longest poll sleep while timers are armed      */
#define ACCEPT_PAUSE_MS 100 /* listener rest after a failing accept()        */

/* Test seam (src/posix/e9p_tcp_hooks.h). Production builds use libc. */
#ifdef E9P_TCP_TEST_HOOKS
#include "e9p_tcp_hooks.h"
#define X_CALLOC e9p_hk_calloc
#define X_MALLOC e9p_hk_malloc
#define X_FREE e9p_hk_free
#define X_SETSOCKOPT e9p_hk_setsockopt
#define X_CLOSE e9p_hk_close
#define X_NOW e9p_hk_now_ms
#define X_POLL e9p_hk_poll
#define X_ACCEPT4 e9p_hk_accept4
#define X_RECV e9p_hk_recv
#define X_SEND e9p_hk_send
#else
#define X_CALLOC calloc
#define X_MALLOC malloc
#define X_FREE free
#define X_SETSOCKOPT setsockopt
#define X_CLOSE close
#define X_NOW now_ms_real
#define X_POLL poll
#define X_ACCEPT4 accept4
#define X_RECV recv
#define X_SEND send
#endif

typedef struct conn {
    int fd; /* -1 = free */
    e9p_session *sess;
    e9p_fid *fids;
    uint8_t *rx, *tx;
    uint32_t rx_have, rx_need;
    size_t tx_len, tx_off;
    uint64_t t_admit, t_last_io, t_frame_start, t_tx_progress;
    /* Setup window (B03): armed at admission, disarmed by the first accepted
     * Tattach, re-armed once by a Tversion on an established connection. The
     * start time is never moved by input, so nothing can extend it. */
    uint64_t t_setup;
    uint8_t setup_armed, established;
    const char *close_why; /* set by conn_serve when it asks to close */
    struct sockaddr_storage peer;
    socklen_t peer_len;
} conn;

typedef struct waiter {
    int fd;
    uint64_t t_start;
    struct sockaddr_storage peer;
    socklen_t peer_len;
} waiter;

struct e9p_tcp_server {
    e9p_tcp_config cfg;
    int lfd;
    uint16_t port;
    volatile sig_atomic_t stop;
    conn *c;
    waiter *w;
    unsigned n_w;
    struct pollfd *pfd;
    e9p_tcp_stats st;
    unsigned fid_peak;
    e9p_tcp_sockopt_report last_opts;
    int have_opts;
    uint64_t accept_pause_until; /* listener not polled before this time */
    int accept_paused;
};

/* ---- small helpers ---------------------------------------------------- */

/* Monotonic milliseconds. Always read the clock at the moment a timestamp is
 * needed: callbacks (provider clunk/read, the admission hook, logging) can take
 * long, and a value sampled before them would charge their time to someone
 * else's deadline. */
#ifndef E9P_TCP_TEST_HOOKS
static uint64_t now_ms_real(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u;
}
#endif
static uint64_t now_ms(void)
{
    return X_NOW();
}

static void logf_(const e9p_tcp_server *s, const char *fmt, ...)
{
    va_list ap;
    struct timespec ts;
    if (!s->cfg.log)
        return;
    clock_gettime(CLOCK_REALTIME, &ts); /* epoch ms prefix, to time events */
    fprintf(s->cfg.log, "[%llu.%03llu] ", (unsigned long long)ts.tv_sec,
            (unsigned long long)ts.tv_nsec / 1000000u);
    va_start(ap, fmt);
    vfprintf(s->cfg.log, fmt, ap);
    va_end(ap);
    fputc('\n', s->cfg.log);
    fflush(s->cfg.log);
}

static void peer_str(const struct sockaddr_storage *a, char *out, size_t n)
{
    if (a->ss_family == AF_INET) {
        const struct sockaddr_in *in = (const struct sockaddr_in *)a;
        char ip[INET_ADDRSTRLEN];
        inet_ntop(AF_INET, &in->sin_addr, ip, sizeof ip);
        snprintf(out, n, "%s:%u", ip, (unsigned)ntohs(in->sin_port));
    } else {
        snprintf(out, n, "?");
    }
}

static uint32_t span_ms(uint64_t now, uint64_t then)
{
    uint64_t d = now >= then ? now - then : 0;
    return d > 0xffffffffu ? 0xffffffffu : (uint32_t)d;
}

/* Apply one socket option. REQUIRED options carry the configured liveness
 * policy; OPTIONAL ones only tune latency or buffers. Failures are counted,
 * logged with the errno, and never ignored. */
static int set_opt(e9p_tcp_server *s, e9p_tcp_sockopt_report *r, int fd,
                   int level, int name, const void *v, socklen_t l,
                   int required, const char *label)
{
    int e;
    if (X_SETSOCKOPT(fd, level, name, v, l) == 0)
        return 0;
    e = errno;
    if (required) {
        r->required_failed++;
        s->st.sockopt_required_failed++;
    } else {
        r->optional_failed++;
        s->st.sockopt_optional_failed++;
    }
    logf_(s, "sockopt %s failed (%s): %s", label,
          required ? "required" : "optional", strerror(e));
    return -1;
}

/* Read back what is in force. A failed read yields -1 and is COUNTED as a
 * diagnostic gap; it never changes whether the connection is served. */
static int get_int(e9p_tcp_server *s, e9p_tcp_sockopt_report *r, int fd,
                   int level, int name)
{
    unsigned v = 0; /* every option read here is a non-negative int/unsigned */
    socklen_t l = sizeof v;
    if (getsockopt(fd, level, name, &v, &l) != 0 || v > (unsigned)INT_MAX) {
        r->readback_failed++;
        s->st.sockopt_readback_failed++;
        return -1;
    }
    return (int)v;
}

/* Returns 0 to serve the connection, -1 to refuse it. */
static int tune_socket(e9p_tcp_server *s, int fd)
{
    e9p_tcp_sockopt_report r;
    int one = 1;
    memset(&r, 0, sizeof r);
    set_opt(s, &r, fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one, 0,
            "TCP_NODELAY");
    if (s->cfg.keepalive_idle_s) {
        int idle = (int)s->cfg.keepalive_idle_s;
        int intvl = (int)s->cfg.keepalive_intvl_s;
        int cnt = (int)s->cfg.keepalive_cnt;
        set_opt(s, &r, fd, SOL_SOCKET, SO_KEEPALIVE, &one, sizeof one, 1,
                "SO_KEEPALIVE");
        set_opt(s, &r, fd, IPPROTO_TCP, TCP_KEEPIDLE, &idle, sizeof idle, 1,
                "TCP_KEEPIDLE");
        if (intvl > 0)
            set_opt(s, &r, fd, IPPROTO_TCP, TCP_KEEPINTVL, &intvl,
                    sizeof intvl, 1, "TCP_KEEPINTVL");
        if (cnt > 0)
            set_opt(s, &r, fd, IPPROTO_TCP, TCP_KEEPCNT, &cnt, sizeof cnt, 1,
                    "TCP_KEEPCNT");
    }
    if (s->cfg.user_timeout_ms) {
        unsigned ut = s->cfg.user_timeout_ms;
        set_opt(s, &r, fd, IPPROTO_TCP, TCP_USER_TIMEOUT, &ut, sizeof ut, 1,
                "TCP_USER_TIMEOUT");
    }
    if (s->cfg.sndbuf > 0)
        set_opt(s, &r, fd, SOL_SOCKET, SO_SNDBUF, &s->cfg.sndbuf,
                sizeof(int), 0, "SO_SNDBUF");
    if (s->cfg.rcvbuf > 0)
        set_opt(s, &r, fd, SOL_SOCKET, SO_RCVBUF, &s->cfg.rcvbuf,
                sizeof(int), 0, "SO_RCVBUF");

    /* What is actually in force now, as the kernel reports it. */
    r.nodelay = get_int(s, &r, fd, IPPROTO_TCP, TCP_NODELAY);
    r.keepalive = get_int(s, &r, fd, SOL_SOCKET, SO_KEEPALIVE);
    r.keepidle_s = get_int(s, &r, fd, IPPROTO_TCP, TCP_KEEPIDLE);
    r.keepintvl_s = get_int(s, &r, fd, IPPROTO_TCP, TCP_KEEPINTVL);
    r.keepcnt = get_int(s, &r, fd, IPPROTO_TCP, TCP_KEEPCNT);
    r.user_timeout_ms = get_int(s, &r, fd, IPPROTO_TCP, TCP_USER_TIMEOUT);
    r.sndbuf = get_int(s, &r, fd, SOL_SOCKET, SO_SNDBUF);
    r.rcvbuf = get_int(s, &r, fd, SOL_SOCKET, SO_RCVBUF);
    r.degraded = r.required_failed > 0;
    r.refused = r.required_failed > 0 && !s->cfg.allow_degraded_sockopts;
    s->last_opts = r;
    s->have_opts = 1;
    logf_(s, "sockopts nodelay=%d keepalive=%d idle=%d intvl=%d cnt=%d "
             "user_timeout=%d sndbuf=%d rcvbuf=%d failed(required=%u "
             "optional=%u)",
          r.nodelay, r.keepalive, r.keepidle_s, r.keepintvl_s, r.keepcnt,
          r.user_timeout_ms, r.sndbuf, r.rcvbuf, r.required_failed,
          r.optional_failed);
    if (r.readback_failed)
        logf_(s, "sockopt read-back failed for %u option(s): effective "
                 "values unknown (service unaffected)", r.readback_failed);
    if (r.required_failed) {
        if (r.refused) {
            s->st.sockopt_refused++;
            return -1;
        }
        s->st.sockopt_degraded++;
        logf_(s, "DEGRADED: %u required socket option(s) failed; serving with "
                 "a weaker liveness policy than configured",
              r.required_failed);
    }
    return 0;
}

/* ---- configuration ---------------------------------------------------- */

void e9p_tcp_config_default(e9p_tcp_config *cfg)
{
    memset(cfg, 0, sizeof *cfg);
    cfg->bind_addr = "127.0.0.1";
    cfg->port = 5640;
    cfg->msize_max = 8192;
    cfg->max_fids = 64;
    cfg->max_conns = 1;
    cfg->max_waiting = 1;
    cfg->grace_ms = 3000;
    cfg->frame_timeout_ms = 5000;
    cfg->setup_timeout_ms = 10000;
    cfg->send_timeout_ms = 10000;
    cfg->keepalive_idle_s = 30;
    cfg->keepalive_intvl_s = 5;
    cfg->keepalive_cnt = 3;
}

/* ---- connection life cycle -------------------------------------------- */

static void conn_close(e9p_tcp_server *s, conn *c, const char *why)
{
    char ps[64];
    unsigned peak;
    if (c->fd < 0)
        return;
    peer_str(&c->peer, ps, sizeof ps);
    peak = e9p_session_fids_peak(c->sess);
    if (peak > s->fid_peak)
        s->fid_peak = peak;
    logf_(s, "close  %s (%s), fids open %u, peak %u", ps, why,
          (unsigned)e9p_session_fids_in_use(c->sess), peak);
    e9p_session_reset(c->sess); /* provider clunk runs for every open fid */
    X_CLOSE(c->fd);
    c->fd = -1;
    s->st.closed++;
    s->st.active--;
}

/* Admission starts the setup window. The clock is read HERE, at the actual
 * promotion, not taken from the caller: the caller's value predates any
 * callback that ran while freeing the slot (clunk, hook) and would charge that
 * time to the newcomer. Queue time (grace) is a separate budget, see
 * admit_waiting(). */
static void conn_start(e9p_tcp_server *s, conn *c, int fd,
                       const struct sockaddr_storage *peer, socklen_t plen)
{
    char ps[64];
    uint64_t now = now_ms();
    c->fd = fd;
    c->rx_have = 0;
    c->rx_need = 4;
    c->tx_len = c->tx_off = 0;
    c->t_admit = c->t_last_io = c->t_tx_progress = now;
    c->t_frame_start = 0;
    c->established = 0;
    c->setup_armed = s->cfg.setup_timeout_ms != 0;
    c->t_setup = now;
    c->close_why = NULL;
    c->peer = *peer;
    c->peer_len = plen;
    e9p_session_reset(c->sess); /* clean slate, as the contract says */
    s->st.accepted++;
    s->st.active++;
    if (s->st.active > s->st.peak_active)
        s->st.peak_active = s->st.active;
    peer_str(peer, ps, sizeof ps);
    logf_(s, "admit  %s", ps);
}

static void waiter_drop(e9p_tcp_server *s, unsigned i, const char *why,
                        int counted_reject)
{
    char ps[64];
    peer_str(&s->w[i].peer, ps, sizeof ps);
    logf_(s, "refuse %s (%s)", ps, why);
    X_CLOSE(s->w[i].fd);
    if (counted_reject)
        s->st.rejected++;
    memmove(&s->w[i], &s->w[i + 1], (s->n_w - i - 1) * sizeof s->w[0]);
    s->n_w--;
}

static conn *free_slot(e9p_tcp_server *s)
{
    unsigned i;
    for (i = 0; i < s->cfg.max_conns; i++)
        if (s->c[i].fd < 0)
            return &s->c[i];
    return NULL;
}

static e9p_tcp_phase conn_phase(const conn *c)
{
    if (c->established)
        return E9P_PHASE_ESTABLISHED;
    return e9p_session_msize(c->sess) ? E9P_PHASE_NEGOTIATED : E9P_PHASE_NEW;
}

static uint32_t setup_left(const e9p_tcp_server *s, const conn *c, uint64_t now)
{
    uint32_t used;
    if (!c->setup_armed)
        return 0;
    used = span_ms(now, c->t_setup);
    return used < s->cfg.setup_timeout_ms ? s->cfg.setup_timeout_ms - used : 0;
}

/* Promote, evict, expire. Called once per loop iteration and after accept.
 * Priority (documented in docs/transport.md section 4): for each waiter, in
 * queue order, (1) a free slot promotes it, even if its grace period has just
 * run out; (2) otherwise the admission hook decides (REJECT, EVICT or HOLD);
 * (3) otherwise an expired grace period refuses it. The clock is re-read for
 * every waiter because hook and clunk callbacks may take time. */
static void admit_waiting(e9p_tcp_server *s, uint64_t now)
{
    unsigned i = 0;
    while (i < s->n_w) {
        waiter *w;
        conn *slot;
        now = now_ms();
        w = &s->w[i];
        slot = free_slot(s);
        if (slot) {
            int fd = w->fd;
            struct sockaddr_storage peer = w->peer;
            socklen_t plen = w->peer_len;
            memmove(&s->w[i], &s->w[i + 1],
                    (s->n_w - i - 1) * sizeof s->w[0]);
            s->n_w--;
            conn_start(s, slot, fd, &peer, plen);
            continue; /* same index now names the next waiter */
        }
        if (s->cfg.admit) {
            e9p_tcp_conn_info info[E9P_TCP_MAX_CONNS];
            unsigned n = 0, k;
            int evict = -1;
            e9p_admit d;
            for (k = 0; k < s->cfg.max_conns; k++) {
                conn *c = &s->c[k];
                if (c->fd < 0)
                    continue;
                info[n].slot = (int)k;
                info[n].idle_ms = span_ms(now, c->t_last_io);
                info[n].age_ms = span_ms(now, c->t_admit);
                info[n].peer = c->peer;
                info[n].peer_len = c->peer_len;
                info[n].phase = conn_phase(c);
                info[n].setup_left_ms = setup_left(s, c, now);
                n++;
            }
            d = s->cfg.admit(s->cfg.admit_user,
                             (const struct sockaddr *)&w->peer, w->peer_len,
                             span_ms(now, w->t_start), info, n, &evict);
            if (d == E9P_ADMIT_REJECT) {
                waiter_drop(s, i, "refused by policy", 1);
                continue;
            }
            if (d == E9P_ADMIT_EVICT && evict >= 0 &&
                (unsigned)evict < s->cfg.max_conns &&
                s->c[evict].fd >= 0) {
                conn_close(s, &s->c[evict], "evicted by policy");
                s->st.evicted++;
                continue; /* re-examine this waiter: a slot is free now */
            }
        }
        if (span_ms(now, w->t_start) >= s->cfg.grace_ms) {
            waiter_drop(s, i, "grace period expired", 1);
            continue;
        }
        i++;
    }
}

/* At most ACCEPTS_PER_TURN accept() calls per loop iteration, so a flood of
 * new connections cannot delay established sessions, timers or the rest of
 * the firmware. What is left stays in the listen queue; the listening socket
 * is still readable, so the next iteration continues at once. */
static void do_accept(e9p_tcp_server *s)
{
    int budget = E9P_TCP_ACCEPTS_PER_TURN;
    while (budget > 0) {
        struct sockaddr_storage peer;
        socklen_t plen = sizeof peer;
        int fd = X_ACCEPT4(s->lfd, (struct sockaddr *)&peer, &plen,
                           SOCK_NONBLOCK | SOCK_CLOEXEC);
        budget--; /* every attempt counts, including EINTR */
        if (fd < 0) {
            int e = errno;
            if (e == EINTR)
                continue;
            if (e == EAGAIN || e == EWOULDBLOCK)
                return; /* queue drained */
            /* EMFILE, ENFILE, ENOBUFS, ENOMEM, ECONNABORTED...: the pending
             * connection stays queued and the listener stays readable, so
             * retrying at once would spin. Stop polling ONLY the listener for
             * ACCEPT_PAUSE_MS; established sessions and timers go on. */
            s->st.accept_errors++;
            s->accept_paused = 1;
            s->accept_pause_until = now_ms() + ACCEPT_PAUSE_MS;
            logf_(s, "accept failed: %s; listener paused %u ms", strerror(e),
                  (unsigned)ACCEPT_PAUSE_MS);
            return;
        }
        if (!free_slot(s) && s->n_w >= s->cfg.max_waiting) {
            char ps[64];
            peer_str(&peer, ps, sizeof ps);
            logf_(s, "refuse %s (table and wait queue full)", ps);
            X_CLOSE(fd);
            s->st.rejected++;
            continue;
        }
        if (tune_socket(s, fd) < 0) {
            char ps[64];
            peer_str(&peer, ps, sizeof ps);
            logf_(s, "refuse %s (required socket option failed)", ps);
            X_CLOSE(fd);
            s->st.rejected++;
            continue;
        }
        s->w[s->n_w].fd = fd;
        s->w[s->n_w].t_start = now_ms();
        s->w[s->n_w].peer = peer;
        s->w[s->n_w].peer_len = plen;
        s->n_w++;
        admit_waiting(s, now_ms());
    }
    s->st.accept_budget_hits++;
}

/* ---- request serving -------------------------------------------------- */

/* 1 = reply still queued, 0 = fully sent, -1 = close */
static int conn_flush(e9p_tcp_server *s, conn *c)
{
    while (c->tx_off < c->tx_len) {
        ssize_t n = X_SEND(c->fd, c->tx + c->tx_off, c->tx_len - c->tx_off,
                           MSG_NOSIGNAL);
        if (n > 0) {
            /* progress is dated when it happens, not before a callback */
            c->t_tx_progress = c->t_last_io = now_ms();
            c->tx_off += (size_t)n;
            s->st.bytes_tx += (uint64_t)n;
            continue;
        }
        if (n < 0 && errno == EINTR)
            continue;
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK))
            return 1;
        return -1;
    }
    c->tx_len = c->tx_off = 0;
    return 0;
}

static uint32_t le32(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 |
           (uint32_t)p[3] << 24;
}

/* Diagnostic correlation for one exchange (M002-G): the request tag and, for
 * the request types that carry them, fid, offset and count; for an Rwrite or
 * Rread the count the reply carries. Read-only view of the frames already in
 * the connection buffers. Identifiers and numbers ONLY: no payload byte (Twrite
 * data, Rread data, names, stat records) is ever formatted. Each field is
 * bounds-checked against the size the frame declares; a frame too short for a
 * field simply omits it. Appended after the historical text of the line, which
 * is unchanged (tests/lib_errno_oracle.sh and tests/lib_msize.sh match it). */
static void ids_add(char *out, size_t cap, size_t *n, const char *fmt, ...)
{
    va_list ap;
    int w;
    if (*n + 1 >= cap)
        return;
    va_start(ap, fmt);
    w = vsnprintf(out + *n, cap - *n, fmt, ap);
    va_end(ap);
    if (w > 0)
        *n = (size_t)w < cap - *n ? *n + (size_t)w : cap - 1;
}

static void ids_str(const e9p_tcp_server *s, const conn *c, char *out,
                    size_t cap)
{
    uint32_t rsz = le32(c->rx);
    unsigned rt = c->rx[4], tt = c->tx[4];
    size_t n = 0;
    out[0] = 0;
    if (rsz < 7 || rsz > s->cfg.msize_max || c->tx_len < 7)
        return;
    ids_add(out, cap, &n, " [tag=%u", (unsigned)(c->rx[5] | (c->rx[6] << 8)));
    switch (rt) {
    case 110: case 112: case 114: case 116: case 118: case 120: case 122:
    case 124: case 126: /* fid is the first field of these requests */
        if (rsz >= 11)
            ids_add(out, cap, &n, " fid=%u", le32(c->rx + 7));
        break;
    default:
        break;
    }
    if ((rt == 116 || rt == 118) && rsz >= 23) {
        uint64_t off = (uint64_t)le32(c->rx + 11) | (uint64_t)le32(c->rx + 15) << 32;
        ids_add(out, cap, &n, " off=%llu count=%u", (unsigned long long)off,
                le32(c->rx + 19));
    }
    if ((tt == 117 || tt == 119) && c->tx_len >= 11)
        ids_add(out, cap, &n, " rcount=%u", le32(c->tx + 7));
    ids_add(out, cap, &n, "]");
}

static void log_exchange(const e9p_tcp_server *s, const conn *c)
{
    char ps[64], ids[128];
    unsigned rt, tt;
    if (!s->cfg.log || s->cfg.log_level < 1)
        return;
    peer_str(&c->peer, ps, sizeof ps);
    rt = c->rx[4];
    tt = c->tx[4];
    ids_str(s, c, ids, sizeof ids);
    if (rt == 100 && tt == 101 && c->tx_len >= 11) { /* Rversion implies a valid Tversion */
        /* Tversion/Rversion: the two msize values that were really on the
         * wire (client request, value accepted by the core). Experiment
         * scripts read these; do not reformat (tests/lib_msize.sh). */
        uint32_t req = (uint32_t)c->rx[7] | (uint32_t)c->rx[8] << 8 |
                       (uint32_t)c->rx[9] << 16 | (uint32_t)c->rx[10] << 24;
        uint32_t acc = (uint32_t)c->tx[7] | (uint32_t)c->tx[8] << 8 |
                       (uint32_t)c->tx[9] << 16 | (uint32_t)c->tx[10] << 24;
        logf_(s, "  %s Tversion msize=%u -> Rversion msize=%u", ps,
              (unsigned)req, (unsigned)acc);
    }
    if (tt == 107 && c->tx_len >= 9) { /* Rerror: show the text */
        unsigned n = (unsigned)(c->tx[7] | (c->tx[8] << 8));
        if (n > c->tx_len - 9)
            n = (unsigned)c->tx_len - 9;
        logf_(s, "  %s T%u -> Rerror \"%.*s\"%s", ps, rt, (int)n,
              (const char *)c->tx + 9, ids);
    } else {
        logf_(s, "  %s T%u -> R%u (%zu bytes)%s", ps, rt, tt, c->tx_len, ids);
    }
}

enum { DL_NONE = 0, DL_SETUP, DL_FRAME, DL_SEND };

/* Which deadline, if any, has passed for this connection. Pure function of
 * the connection and the clock; the caller decides what to do. */
static int deadline_hit(const e9p_tcp_server *s, const conn *c, uint64_t now)
{
    if (s->cfg.setup_timeout_ms && c->setup_armed &&
        span_ms(now, c->t_setup) >= s->cfg.setup_timeout_ms)
        return DL_SETUP;
    if (s->cfg.frame_timeout_ms && c->t_frame_start &&
        span_ms(now, c->t_frame_start) >= s->cfg.frame_timeout_ms)
        return DL_FRAME;
    if (s->cfg.send_timeout_ms && c->tx_off < c->tx_len &&
        span_ms(now, c->t_tx_progress) >= s->cfg.send_timeout_ms)
        return DL_SEND;
    return DL_NONE;
}

static const char *deadline_name(int d)
{
    return d == DL_SETUP ? "setup deadline expired"
         : d == DL_FRAME ? "partial frame timed out"
                         : "reply not draining";
}

static void deadline_count(e9p_tcp_server *s, int d)
{
    s->st.timeouts++;
    if (d == DL_SETUP)
        s->st.setup_timeouts++;
}

/* Would the core reach its Tversion handler (which resets the session) for
 * the complete frame in c->rx? It does exactly when the frame unpacks cleanly
 * with type Tversion; a malformed Tversion gets an Rerror and NO reset. The
 * raw type byte alone is not enough. */
static int frame_is_tversion(const e9p_tcp_server *s, const conn *c)
{
    e9p_msg m;
    uint32_t limit = e9p_session_msize(c->sess);
    if (!limit)
        limit = s->cfg.msize_max;
    return e9p_unpack(c->rx, c->rx_need, limit, &m) == E9P_OK &&
           m.type == E9P_TVERSION;
}

/* Lifecycle bookkeeping after the core handled one request. */
static void phase_after(e9p_tcp_server *s, conn *c, int was_tversion)
{
    uint64_t now = now_ms();
    if (was_tversion && c->established) {
        /* The core reset the session: a new negotiation, a new bounded window.
         * Repeating Tversion while NOT established changes nothing. */
        c->established = 0;
        s->st.renegotiations++;
        c->setup_armed = s->cfg.setup_timeout_ms != 0;
        c->t_setup = now;
        logf_(s, "renegotiation: back to setup, window %u ms",
              (unsigned)s->cfg.setup_timeout_ms);
    }
    if (!c->established && e9p_session_fids_in_use(c->sess) > 0) {
        char ps[64];
        c->established = 1;
        c->setup_armed = 0;
        peer_str(&c->peer, ps, sizeof ps);
        logf_(s, "establish %s after %u ms", ps, span_ms(now, c->t_admit));
    }
}

/* Returns 0 to keep the connection, -1 to close it (c->close_why says why). */
static int conn_serve(e9p_tcp_server *s, conn *c)
{
    int budget = FRAMES_PER_TURN;
    c->close_why = NULL;
    while (budget-- > 0) {
        uint64_t now = now_ms();
        int d = deadline_hit(s, c, now);
        if (d != DL_NONE && d != DL_SEND) {
            /* Late input is not processed: close before reading more. */
            deadline_count(s, d);
            c->close_why = deadline_name(d);
            return -1;
        }
        while (c->rx_have < c->rx_need) {
            ssize_t n = X_RECV(c->fd, c->rx + c->rx_have,
                             c->rx_need - c->rx_have, 0);
            if (n > 0) {
                if (c->rx_have == 0)
                    c->t_frame_start = now;
                c->rx_have += (uint32_t)n;
                c->t_last_io = now;
                s->st.bytes_rx += (uint64_t)n;
                if (c->rx_have == 4 && c->rx_need == 4) {
                    uint32_t bound = e9p_session_msize(c->sess);
                    uint32_t size = 0;
                    if (!bound)
                        bound = s->cfg.msize_max;
                    if (e9p_frame_size(c->rx, 4, bound, &size) != E9P_OK) {
                        s->st.drops++;
                        logf_(s, "bad frame size field");
                        c->close_why = "bad frame size";
                        return -1;
                    }
                    c->rx_need = size;
                }
                continue;
            }
            if (n == 0) {
                if (c->rx_have)
                    logf_(s, "peer closed in the middle of a frame");
                return -1;
            }
            if (errno == EINTR)
                continue;
            if (errno == EAGAIN || errno == EWOULDBLOCK)
                return 0;
            return -1;
        }
        /* One complete frame is in rx. Judge it against the deadlines with a
         * fresh clock BEFORE dispatch: a frame that completes after its
         * deadline (loop delayed, or the rest arrived late) must have no
         * effect. The decision is made here, not left to the timer sweep. */
        now = now_ms();
        d = deadline_hit(s, c, now);
        if (d != DL_NONE && d != DL_SEND) {
            deadline_count(s, d);
            c->close_why = deadline_name(d);
            logf_(s, "late frame T%u discarded before dispatch", c->rx[4]);
            return -1;
        }
        {
            size_t tx_len = 0;
            int is_tversion = frame_is_tversion(s, c);
            e9p_result r = e9p_session_handle(c->sess, c->rx, c->rx_need,
                                              c->tx, s->cfg.msize_max,
                                              &tx_len);
            c->rx_have = 0;
            c->rx_need = 4;
            c->t_frame_start = 0;
            s->st.frames++;
            if (r == E9P_DROP) {
                s->st.drops++;
                logf_(s, "core dropped the connection");
                c->close_why = "core dropped";
                return -1;
            }
            phase_after(s, c, is_tversion);
            if (r == E9P_DONE) {
                int f;
                c->tx_len = tx_len;
                c->tx_off = 0;
                c->t_tx_progress = now_ms(); /* queued after the callbacks */
                log_exchange(s, c);
                f = conn_flush(s, c);
                if (f < 0)
                    return -1;
                if (f > 0) {
                    s->st.partial_sends++;
                    return 0; /* stop reading until the reply drains */
                }
            }
            /* E9P_PENDING: reserved; nothing to send. */
        }
    }
    return 0;
}

/* ---- public API ------------------------------------------------------- */

e9p_tcp_server *e9p_tcp_create(const e9p_tcp_config *cfg, int *err)
{
    e9p_tcp_server *s;
    struct sockaddr_in a;
    socklen_t alen = sizeof a;
    unsigned i;
    int one = 1, e = EINVAL;
    e9p_config ec;

    if (err)
        *err = EINVAL;
    if (!cfg || !cfg->provider || cfg->max_conns < 1 ||
        cfg->max_conns > E9P_TCP_MAX_CONNS ||
        cfg->max_waiting > E9P_TCP_MAX_WAITING || cfg->max_fids < 1 ||
        cfg->msize_max < E9P_MSIZE_MIN ||
        cfg->keepalive_idle_s > INT_MAX || cfg->keepalive_intvl_s > INT_MAX ||
        cfg->keepalive_cnt > INT_MAX || cfg->user_timeout_ms > INT_MAX ||
        cfg->sndbuf < 0 || cfg->rcvbuf < 0)
        return NULL;
    s = X_CALLOC(1, sizeof *s);
    if (!s) {
        if (err)
            *err = ENOMEM;
        return NULL;
    }
    s->cfg = *cfg;
    if (!s->cfg.bind_addr)
        s->cfg.bind_addr = "127.0.0.1";
    s->lfd = -1;
    /* calloc zeroes fd to 0, a VALID descriptor number. Mark every slot free
     * (-1) before anything else can fail: destroy closes fd >= 0 (C01). */
    s->c = X_CALLOC(cfg->max_conns, sizeof *s->c);
    if (s->c)
        for (i = 0; i < cfg->max_conns; i++)
            s->c[i].fd = -1;
    s->w = X_CALLOC(cfg->max_waiting + 1u, sizeof *s->w);
    s->pfd = X_CALLOC(1u + cfg->max_conns + cfg->max_waiting, sizeof *s->pfd);
    if (!s->c || !s->w || !s->pfd) {
        e = ENOMEM;
        goto fail;
    }
    ec.msize_max = cfg->msize_max;
    ec.max_fids = cfg->max_fids;
    ec.max_pending = 0;
    for (i = 0; i < cfg->max_conns; i++) {
        conn *c = &s->c[i];
        c->fd = -1;
        c->sess = X_CALLOC(1, sizeof *c->sess);
        c->fids = X_CALLOC(cfg->max_fids, sizeof *c->fids);
        c->rx = X_MALLOC(cfg->msize_max);
        c->tx = X_MALLOC(cfg->msize_max);
        if (!c->sess || !c->fids || !c->rx || !c->tx) {
            e = ENOMEM;
            goto fail;
        }
        if (e9p_session_init(c->sess, c->fids, cfg->max_fids, &ec,
                             cfg->provider, cfg->provider_ctx) != E9P_OK) {
            e = EINVAL; /* bad config or invalid resource tree */
            goto fail;
        }
    }
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET;
    a.sin_port = htons(cfg->port);
    if (inet_pton(AF_INET, s->cfg.bind_addr, &a.sin_addr) != 1)
        goto fail;
    s->lfd = socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (s->lfd < 0) {
        e = errno;
        goto fail;
    }
    if (X_SETSOCKOPT(s->lfd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one) != 0)
        s->st.sockopt_optional_failed++; /* listener: restart may need a wait */
    if (bind(s->lfd, (struct sockaddr *)&a, sizeof a) < 0 ||
        listen(s->lfd, 8) < 0 ||
        getsockname(s->lfd, (struct sockaddr *)&a, &alen) < 0) {
        e = errno;
        goto fail;
    }
    s->port = ntohs(a.sin_port);
    if (err)
        *err = 0;
    return s;
fail:
    if (err)
        *err = e;
    e9p_tcp_destroy(s);
    return NULL;
}

uint16_t e9p_tcp_port(const e9p_tcp_server *srv)
{
    return srv->port;
}

void e9p_tcp_stop(e9p_tcp_server *srv)
{
    srv->stop = 1;
}

/* Drop queued connections whose peer already closed. A peek reads nothing:
 * 0 means orderly close, ECONNRESET and friends mean reset; data (a queued
 * Tversion) or EAGAIN mean the peer is still there. */
static void waiters_drop_dead(e9p_tcp_server *s)
{
    unsigned i = 0;
    while (i < s->n_w) {
        char b;
        ssize_t r = recv(s->w[i].fd, &b, 1, MSG_PEEK | MSG_DONTWAIT);
        if (r == 0 || (r < 0 && errno != EAGAIN && errno != EWOULDBLOCK &&
                       errno != EINTR))
            waiter_drop(s, i, "peer left while waiting", 0);
        else
            i++;
    }
}

/* Close every connection whose deadline has passed. Tolerance: a deadline is
 * noticed at the next loop iteration, i.e. within TICK_MS plus however long
 * the loop was blocked elsewhere (provider callbacks, other connections). */
static void expire_deadlines(e9p_tcp_server *s)
{
    unsigned i;
    for (i = 0; i < s->cfg.max_conns; i++) {
        conn *c = &s->c[i];
        int d;
        if (c->fd < 0)
            continue;
        /* fresh clock per connection: closing one runs provider clunk */
        d = deadline_hit(s, c, now_ms());
        if (d != DL_NONE) {
            deadline_count(s, d);
            conn_close(s, c, deadline_name(d));
        }
    }
}

int e9p_tcp_run_once(e9p_tcp_server *s, int timeout_ms)
{
    unsigned i, n = 0, nw_pos, k;
    unsigned conn_of[E9P_TCP_MAX_CONNS];
    int timers = 0, rc;

    if (s->stop)
        return -1;
    /* Deadlines first: a connection that is already late is closed before
     * any of its pending input is read, so late input has no effect. */
    expire_deadlines(s);
    admit_waiting(s, now_ms());

    if (s->accept_paused && now_ms() >= s->accept_pause_until)
        s->accept_paused = 0;
    /* A negative fd is ignored by poll(): the listener rests, nothing else. */
    s->pfd[n].fd = s->accept_paused ? -1 : s->lfd;
    s->pfd[n].events = POLLIN;
    s->pfd[n].revents = 0;
    if (s->accept_paused)
        timers = 1;
    n++;
    for (i = 0; i < s->cfg.max_conns; i++) {
        conn *c = &s->c[i];
        if (c->fd < 0)
            continue;
        s->pfd[n].fd = c->fd;
        s->pfd[n].events = (c->tx_off < c->tx_len) ? POLLOUT : POLLIN;
        s->pfd[n].revents = 0;
        conn_of[n - 1] = i;
        if (c->t_frame_start || c->tx_off < c->tx_len || c->setup_armed)
            timers = 1;
        n++;
    }
    nw_pos = n;
    for (i = 0; i < s->n_w; i++) {
        s->pfd[n].fd = s->w[i].fd;
        s->pfd[n].events = POLLRDHUP; /* learn that a waiter gave up */
        s->pfd[n].revents = 0;
        n++;
        timers = 1;
    }
    if (timers && (timeout_ms < 0 || timeout_ms > TICK_MS))
        timeout_ms = TICK_MS;

    rc = X_POLL(s->pfd, n, timeout_ms);
    if (rc < 0 && errno != EINTR)
        return -1;

    if (rc > 0) {
        if (s->pfd[0].revents & POLLIN) {
            do_accept(s);
        }
        for (k = 1; k < nw_pos; k++) {
            conn *c = &s->c[conn_of[k - 1]];
            short re = s->pfd[k].revents;
            if (!re || c->fd != s->pfd[k].fd)
                continue;
            if (re & POLLOUT) {
                int f;
                /* poll() may have slept past a deadline: judge with a fresh
                 * clock BEFORE writing, or late progress would erase the
                 * evidence of the delay. */
                {
                    /* ANY applicable deadline (setup, frame or send) stops
                     * the write; the reason is chosen and counted once. */
                    int dl = deadline_hit(s, c, now_ms());
                    if (dl != DL_NONE) {
                        deadline_count(s, dl);
                        conn_close(s, c, deadline_name(dl));
                        continue;
                    }
                }
                f = conn_flush(s, c);
                if (f < 0) {
                    conn_close(s, c, "send error");
                    continue;
                }
                if (f == 0 && conn_serve(s, c) < 0) {
                    conn_close(s, c, c->close_why ? c->close_why : "closed");
                    continue;
                }
            } else if (re & (POLLIN | POLLHUP | POLLERR)) {
                if (conn_serve(s, c) < 0)
                    conn_close(s, c, c->close_why ? c->close_why : "closed");
            }
        }
        /* Waiters whose peer hung up while queued. Probe each one: the
         * poll results are positional and do_accept() changed the queue. */
        waiters_drop_dead(s);
    }

    /* Timers. */
    expire_deadlines(s);
    admit_waiting(s, now_ms());
    return s->stop ? -1 : 0;
}

void e9p_tcp_run(e9p_tcp_server *s)
{
    while (e9p_tcp_run_once(s, 100) == 0)
        ;
}

void e9p_tcp_stats_get(const e9p_tcp_server *s, e9p_tcp_stats *out)
{
    unsigned i;
    *out = s->st;
    out->waiting = s->n_w;
    out->peak_fids = s->fid_peak;
    for (i = 0; i < s->cfg.max_conns; i++)
        if (s->c[i].fd >= 0) {
            unsigned p = e9p_session_fids_peak(s->c[i].sess);
            if (p > out->peak_fids)
                out->peak_fids = p;
        }
}

int e9p_tcp_sockopts_last(const e9p_tcp_server *s, e9p_tcp_sockopt_report *out)
{
    if (!s->have_opts)
        return -1;
    *out = s->last_opts;
    return 0;
}

void e9p_tcp_destroy(e9p_tcp_server *s)
{
    unsigned i;
    if (!s)
        return;
    if (s->c) {
        for (i = 0; i < s->cfg.max_conns; i++) {
            conn *c = &s->c[i];
            if (c->fd >= 0)
                conn_close(s, c, "server shutdown");
            X_FREE(c->fids);
            X_FREE(c->sess);
            X_FREE(c->rx);
            X_FREE(c->tx);
        }
    }
    while (s->n_w)
        waiter_drop(s, 0, "server shutdown", 0);
    if (s->lfd >= 0)
        X_CLOSE(s->lfd);
    X_FREE(s->c);
    X_FREE(s->w);
    X_FREE(s->pfd);
    X_FREE(s);
}
