/* SPDX-License-Identifier: MIT */
/* Socket-agnostic connection engine. See e9p_net.h and docs/esp32.md.
 *
 * The structure and the ordering rules mirror src/posix/e9p_tcp.c on purpose
 * (docs/transport.md sections 1, 4, 5, 6, including the M002 findings R3 and
 * R4), reduced to one active slot and one waiting slot, and driven by a
 * non-blocking step() instead of poll(). Divergences are marked DIVERGENCE. */
#include "net/e9p_net.h"

#include <string.h>

#define INT32_LIM 0x7fffffffu
#define MAX_INTR_RETRY 16 /* consecutive EINTR before yielding the step */

/* ---- helpers ---------------------------------------------------------- */

static void nlog(const e9p_net *s, const char *fmt, ...)
{
    va_list ap;
    if (!s->cfg.ops.log)
        return;
    va_start(ap, fmt);
    s->cfg.ops.log(s->cfg.ops.user, fmt, ap);
    va_end(ap);
}

/* Always read the clock when a timestamp is needed: callbacks (provider
 * clunk, logging) can take long and a value sampled earlier would charge
 * their time to someone else's deadline (M002 finding R3). */
static uint64_t now_ms(const e9p_net *s)
{
    return s->cfg.ops.now_ms(s->cfg.ops.user);
}

static uint32_t span_ms(uint64_t now, uint64_t then)
{
    uint64_t d = now >= then ? now - then : 0;
    return d > 0xffffffffu ? 0xffffffffu : (uint32_t)d;
}

#define PEER_FMT "%u.%u.%u.%u:%u"
#define PEER_ARGS(p) (unsigned)(p).addr[0], (unsigned)(p).addr[1], \
                     (unsigned)(p).addr[2], (unsigned)(p).addr[3], \
                     (unsigned)(p).port

/* ---- socket options (docs/transport.md section 5) --------------------- */

/* REQUIRED options carry the configured liveness policy; OPTIONAL ones only
 * tune latency. A failure is counted and logged, never ignored. */
static void set_opt(e9p_net *s, e9p_net_sockopt_report *r, int fd,
                    e9p_net_opt opt, int value, int required,
                    const char *label)
{
    int native = 0;
    int rc = s->cfg.ops.setopt(s->cfg.ops.user, fd, opt, value, &native);
    if (rc == 0)
        return;
    if (required) {
        r->required_failed++;
        s->st.sockopt_required_failed++;
    } else {
        r->optional_failed++;
        s->st.sockopt_optional_failed++;
    }
    nlog(s, "sockopt %s failed (%s): %s (native %d)", label,
         required ? "required" : "optional",
         rc == E9P_NET_NOTSUP ? "not supported" : "error", native);
}

static int get_opt(e9p_net *s, e9p_net_sockopt_report *r, int fd,
                   e9p_net_opt opt)
{
    int v = 0;
    if (s->cfg.ops.getopt(s->cfg.ops.user, fd, opt, &v) != 0 || v < 0) {
        r->readback_failed++;
        s->st.sockopt_readback_failed++;
        return -1;
    }
    return v;
}

/* Returns 0 to serve the connection, -1 to refuse it. */
static int tune_socket(e9p_net *s, int fd)
{
    e9p_net_sockopt_report r;
    memset(&r, 0, sizeof r);
    set_opt(s, &r, fd, E9P_NET_OPT_NODELAY, 1, 0, "TCP_NODELAY");
    if (s->cfg.keepalive_idle_s) {
        set_opt(s, &r, fd, E9P_NET_OPT_KEEPALIVE, 1, 1, "SO_KEEPALIVE");
        set_opt(s, &r, fd, E9P_NET_OPT_KEEPIDLE,
                (int)s->cfg.keepalive_idle_s, 1, "TCP_KEEPIDLE");
        if (s->cfg.keepalive_intvl_s)
            set_opt(s, &r, fd, E9P_NET_OPT_KEEPINTVL,
                    (int)s->cfg.keepalive_intvl_s, 1, "TCP_KEEPINTVL");
        if (s->cfg.keepalive_cnt)
            set_opt(s, &r, fd, E9P_NET_OPT_KEEPCNT,
                    (int)s->cfg.keepalive_cnt, 1, "TCP_KEEPCNT");
    }
    r.nodelay = get_opt(s, &r, fd, E9P_NET_OPT_NODELAY);
    r.keepalive = get_opt(s, &r, fd, E9P_NET_OPT_KEEPALIVE);
    r.keepidle_s = get_opt(s, &r, fd, E9P_NET_OPT_KEEPIDLE);
    r.keepintvl_s = get_opt(s, &r, fd, E9P_NET_OPT_KEEPINTVL);
    r.keepcnt = get_opt(s, &r, fd, E9P_NET_OPT_KEEPCNT);
    r.degraded = r.required_failed > 0;
    r.refused = r.required_failed > 0 && !s->cfg.allow_degraded_sockopts;
    s->last_opts = r;
    s->have_opts = 1;
    nlog(s, "sockopts nodelay=%d keepalive=%d idle=%d intvl=%d cnt=%d "
            "failed(required=%u optional=%u)",
         r.nodelay, r.keepalive, r.keepidle_s, r.keepintvl_s, r.keepcnt,
         r.required_failed, r.optional_failed);
    if (r.readback_failed)
        nlog(s, "sockopt read-back failed for %u option(s): effective values "
                "unknown (service unaffected)", r.readback_failed);
    if (r.required_failed) {
        if (r.refused) {
            s->st.sockopt_refused++;
            return -1;
        }
        s->st.sockopt_degraded++;
        nlog(s, "DEGRADED: %u required socket option(s) failed; serving with "
                "a weaker liveness policy than configured", r.required_failed);
    }
    return 0;
}

/* ---- connection life cycle -------------------------------------------- */

static void conn_close(e9p_net *s, const char *why)
{
    e9p_net_conn *c = &s->conn;
    unsigned peak;
    if (c->fd < 0)
        return;
    peak = e9p_session_fids_peak(s->mem.sess);
    if (peak > s->fid_peak)
        s->fid_peak = peak;
    nlog(s, "close  " PEER_FMT " (%s), fids open %u, peak %u",
         PEER_ARGS(c->peer), why,
         (unsigned)e9p_session_fids_in_use(s->mem.sess), peak);
    e9p_session_reset(s->mem.sess); /* provider clunk runs for every open fid */
    s->cfg.ops.close(s->cfg.ops.user, c->fd);
    c->fd = -1;
    s->st.closed++;
    s->st.active--;
}

/* Admission starts the setup window. The clock is read HERE, at the actual
 * promotion, after whatever freed the slot (R3). Queue time is a separate
 * budget (grace_ms) and is never charged to the setup window. */
static void conn_start(e9p_net *s, int fd, const e9p_net_peer *peer)
{
    e9p_net_conn *c = &s->conn;
    uint64_t now = now_ms(s);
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
    e9p_session_reset(s->mem.sess);
    s->st.accepted++;
    s->st.active++;
    if (s->st.active > s->st.peak_active)
        s->st.peak_active = s->st.active;
    nlog(s, "admit  " PEER_FMT, PEER_ARGS(*peer));
}

static void waiter_drop(e9p_net *s, const char *why, int counted_reject)
{
    nlog(s, "refuse " PEER_FMT " (%s)", PEER_ARGS(s->waiter.peer), why);
    s->cfg.ops.close(s->cfg.ops.user, s->waiter.fd);
    s->waiter.fd = -1;
    if (counted_reject)
        s->st.rejected++;
}

/* Promote or expire the waiting connection. Priority (transport.md section
 * 4): (1) a free slot promotes it even if its grace has just run out;
 * (2) otherwise an expired grace refuses it. The default policy has no
 * admission hook (REJECT_NEW + grace), so there is no evict step. */
static void admit_waiting(e9p_net *s)
{
    uint64_t now;
    if (s->waiter.fd < 0)
        return;
    now = now_ms(s);
    if (s->conn.fd < 0) {
        int fd = s->waiter.fd;
        e9p_net_peer peer = s->waiter.peer;
        s->waiter.fd = -1;
        conn_start(s, fd, &peer);
        return;
    }
    if (span_ms(now, s->waiter.t_start) >= s->cfg.grace_ms)
        waiter_drop(s, "grace period expired", 1);
}

/* At most E9P_NET_ACCEPTS_PER_TURN accept() calls per step. */
static void do_accept(e9p_net *s)
{
    int budget = E9P_NET_ACCEPTS_PER_TURN;
    while (budget > 0) {
        e9p_net_peer peer;
        int fd = -1, native = 0, rc;
        memset(&peer, 0, sizeof peer);
        rc = s->cfg.ops.accept(s->cfg.ops.user, &fd, &peer, &native);
        budget--;
        if (rc == 0)
            return; /* queue drained */
        if (rc < 0) {
            /* The pending connection stays queued and the listener stays
             * readable, so retrying at once would spin. Rest only the
             * listener; the established session and the timers go on. */
            s->st.accept_errors++;
            s->accept_paused = 1;
            s->accept_pause_until = now_ms(s) + E9P_NET_ACCEPT_PAUSE_MS;
            nlog(s, "accept failed (native %d); listener paused %u ms", native,
                 (unsigned)E9P_NET_ACCEPT_PAUSE_MS);
            return;
        }
        if (s->conn.fd >= 0 && (s->waiter.fd >= 0 || s->cfg.max_waiting == 0)) {
            nlog(s, "refuse " PEER_FMT " (table and wait queue full)",
                 PEER_ARGS(peer));
            s->cfg.ops.close(s->cfg.ops.user, fd);
            s->st.rejected++;
            continue;
        }
        if (tune_socket(s, fd) < 0) {
            nlog(s, "refuse " PEER_FMT " (required socket option failed)",
                 PEER_ARGS(peer));
            s->cfg.ops.close(s->cfg.ops.user, fd);
            s->st.rejected++;
            continue;
        }
        if (s->conn.fd < 0) {
            /* Free slot: admitted at once. With max_waiting == 0 the only
             * way in. The waiter queue is not used. */
            conn_start(s, fd, &peer);
            continue;
        }
        s->waiter.fd = fd;
        s->waiter.t_start = now_ms(s);
        s->waiter.peer = peer;
        admit_waiting(s);
    }
    s->st.accept_budget_hits++;
}

/* ---- request serving -------------------------------------------------- */

/* The deadline functions are defined below; conn_flush needs them. */
enum { DL_NONE = 0, DL_SETUP, DL_FRAME, DL_SEND };
static int deadline_hit(const e9p_net *s, uint64_t now);
static const char *deadline_name(int d);
static void deadline_count(e9p_net *s, int d);

/* 1 = reply still queued, 0 = fully queued into the send buffer, -1 = close
 * (c->close_why says why).
 *
 * R4: EVERY send() is preceded by a judgement of every applicable deadline
 * (setup, frame, send) with a fresh clock. Time can pass between the check
 * that led here and the write: a log callback, a slow provider, an
 * interrupted or partial send. If any deadline has expired nothing more is
 * written, the reason is chosen once (setup, then frame, then send) and
 * counted once. */
static int conn_flush(e9p_net *s)
{
    e9p_net_conn *c = &s->conn;
    int intr = 0;
    while (c->tx_off < c->tx_len) {
        int native = 0, d;
        long n;
        d = deadline_hit(s, now_ms(s));
        if (d != DL_NONE) {
            deadline_count(s, d);
            c->close_why = deadline_name(d);
            return -1;
        }
        n = s->cfg.ops.send(s->cfg.ops.user, c->fd, s->mem.tx + c->tx_off,
                            c->tx_len - c->tx_off, &native);
        if (n > 0) {
            /* progress is dated when it happens, not before a callback */
            c->t_tx_progress = c->t_last_io = now_ms(s);
            c->tx_off += (size_t)n;
            s->st.bytes_queued += (uint64_t)n;
            intr = 0;
            continue;
        }
        if (n == E9P_NET_INTR && ++intr < MAX_INTR_RETRY)
            continue;
        if (n == E9P_NET_INTR || n == E9P_NET_AGAIN || n == 0)
            return 1;
        c->close_why = "send error";
        return -1;
    }
    c->tx_len = c->tx_off = 0;
    return 0;
}

static void log_exchange(const e9p_net *s)
{
    const e9p_net_conn *c = &s->conn;
    const uint8_t *rx = s->mem.rx, *tx = s->mem.tx;
    unsigned rt, tt;
    if (s->cfg.log_level < 1)
        return;
    rt = rx[4];
    tt = tx[4];
    if (rt == 100 && tt == 101 && c->tx_len >= 11) {
        uint32_t req = (uint32_t)rx[7] | (uint32_t)rx[8] << 8 |
                       (uint32_t)rx[9] << 16 | (uint32_t)rx[10] << 24;
        uint32_t acc = (uint32_t)tx[7] | (uint32_t)tx[8] << 8 |
                       (uint32_t)tx[9] << 16 | (uint32_t)tx[10] << 24;
        nlog(s, "  Tversion msize=%u -> Rversion msize=%u", (unsigned)req,
             (unsigned)acc);
    }
    if (tt == 107 && c->tx_len >= 9) {
        unsigned n = (unsigned)(tx[7] | (tx[8] << 8));
        if (n > c->tx_len - 9)
            n = (unsigned)c->tx_len - 9;
        nlog(s, "  T%u -> Rerror \"%.*s\"", rt, (int)n, (const char *)tx + 9);
    } else {
        nlog(s, "  T%u -> R%u (%u bytes)", rt, tt, (unsigned)c->tx_len);
    }
}

/* Which deadline, if any, has passed. Pure function of state and clock. */
static int deadline_hit(const e9p_net *s, uint64_t now)
{
    const e9p_net_conn *c = &s->conn;
    if (s->cfg.setup_timeout_ms && c->setup_armed &&
        span_ms(now, c->t_setup) >= s->cfg.setup_timeout_ms)
        return DL_SETUP;
    /* rx_have, not t_frame_start, says a frame is in progress: a clock that
     * starts at zero would make a start time of 0 look like "no frame". */
    if (s->cfg.frame_timeout_ms && c->rx_have > 0 &&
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

static void deadline_count(e9p_net *s, int d)
{
    s->st.timeouts++;
    if (d == DL_SETUP)
        s->st.setup_timeouts++;
}

/* Would the core reach its Tversion handler (which resets the session) for
 * the frame in rx? Exactly when the frame unpacks cleanly as Tversion; a
 * malformed one gets an Rerror and NO reset. */
static int frame_is_tversion(const e9p_net *s)
{
    e9p_msg m;
    uint32_t limit = e9p_session_msize(s->mem.sess);
    if (!limit)
        limit = s->cfg.msize_max;
    return e9p_unpack(s->mem.rx, s->conn.rx_need, limit, &m) == E9P_OK &&
           m.type == E9P_TVERSION;
}

static void phase_after(e9p_net *s, int was_tversion)
{
    e9p_net_conn *c = &s->conn;
    uint64_t now = now_ms(s);
    if (was_tversion && c->established) {
        c->established = 0;
        s->st.renegotiations++;
        c->setup_armed = s->cfg.setup_timeout_ms != 0;
        c->t_setup = now;
        nlog(s, "renegotiation: back to setup, window %u ms",
             (unsigned)s->cfg.setup_timeout_ms);
    }
    if (!c->established && e9p_session_fids_in_use(s->mem.sess) > 0) {
        c->established = 1;
        c->setup_armed = 0;
        nlog(s, "establish " PEER_FMT " after %u ms", PEER_ARGS(c->peer),
             span_ms(now, c->t_admit));
    }
}

/* Returns 0 to keep the connection, -1 to close it (c->close_why says why). */
static int conn_serve(e9p_net *s)
{
    e9p_net_conn *c = &s->conn;
    int budget = E9P_NET_FRAMES_PER_TURN;
    c->close_why = NULL;
    while (budget-- > 0) {
        uint64_t now = now_ms(s);
        int d = deadline_hit(s, now);
        int intr = 0;
        if (d != DL_NONE && d != DL_SEND) {
            /* Late input is not processed: close before reading more. */
            deadline_count(s, d);
            c->close_why = deadline_name(d);
            return -1;
        }
        while (c->rx_have < c->rx_need) {
            int native = 0;
            long n = s->cfg.ops.recv(s->cfg.ops.user, c->fd,
                                     s->mem.rx + c->rx_have,
                                     c->rx_need - c->rx_have, &native);
            if (n > 0) {
                intr = 0;
                if (c->rx_have == 0)
                    c->t_frame_start = now;
                c->rx_have += (uint32_t)n;
                c->t_last_io = now;
                s->st.bytes_rx += (uint64_t)n;
                if (c->rx_have == 4 && c->rx_need == 4) {
                    uint32_t bound = e9p_session_msize(s->mem.sess);
                    uint32_t size = 0;
                    if (!bound)
                        bound = s->cfg.msize_max;
                    if (e9p_frame_size(s->mem.rx, 4, bound, &size) != E9P_OK) {
                        s->st.drops++;
                        nlog(s, "bad frame size field");
                        c->close_why = "bad frame size";
                        return -1;
                    }
                    c->rx_need = size;
                }
                continue;
            }
            if (n == 0) {
                if (c->rx_have)
                    nlog(s, "peer closed in the middle of a frame");
                return -1;
            }
            if (n == E9P_NET_INTR && ++intr < MAX_INTR_RETRY)
                continue;
            if (n == E9P_NET_INTR || n == E9P_NET_AGAIN)
                return 0;
            return -1;
        }
        /* One complete frame. Judge it against the deadlines with a fresh
         * clock BEFORE dispatch: a frame that completes after its deadline
         * must have no effect. */
        now = now_ms(s);
        d = deadline_hit(s, now);
        if (d != DL_NONE && d != DL_SEND) {
            deadline_count(s, d);
            c->close_why = deadline_name(d);
            nlog(s, "late frame T%u discarded before dispatch",
                 (unsigned)s->mem.rx[4]);
            return -1;
        }
        {
            size_t tx_len = 0;
            int is_tversion = frame_is_tversion(s);
            e9p_result r = e9p_session_handle(s->mem.sess, s->mem.rx,
                                              c->rx_need, s->mem.tx,
                                              s->cfg.msize_max, &tx_len);
            c->rx_have = 0;
            c->rx_need = 4;
            c->t_frame_start = 0;
            s->st.frames++;
            if (r == E9P_DROP) {
                s->st.drops++;
                nlog(s, "core dropped the connection");
                c->close_why = "core dropped";
                return -1;
            }
            phase_after(s, is_tversion);
            if (r == E9P_DONE) {
                int f;
                c->tx_len = tx_len;
                c->tx_off = 0;
                c->t_tx_progress = now_ms(s); /* queued after the callbacks */
                log_exchange(s);
                f = conn_flush(s);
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

int e9p_net_init(e9p_net *s, const e9p_net_config *cfg, const e9p_net_mem *mem)
{
    e9p_config ec;
    const e9p_net_ops *o;
    if (!s || !cfg || !mem || !cfg->provider || !mem->sess || !mem->fids ||
        !mem->rx || !mem->tx)
        return -1;
    o = &cfg->ops;
    if (!o->now_ms || !o->accept || !o->recv || !o->send || !o->peer_alive ||
        !o->setopt || !o->getopt || !o->close)
        return -1;
    if (cfg->msize_max < E9P_MSIZE_MIN || cfg->max_fids < 1 ||
        cfg->max_waiting > E9P_NET_MAX_WAITING ||
        cfg->keepalive_idle_s > INT32_LIM || cfg->keepalive_intvl_s > INT32_LIM ||
        cfg->keepalive_cnt > INT32_LIM)
        return -1;
    memset(s, 0, sizeof *s);
    s->cfg = *cfg;
    s->mem = *mem;
    s->conn.fd = -1;
    s->waiter.fd = -1;
    ec.msize_max = cfg->msize_max;
    ec.max_fids = cfg->max_fids;
    ec.max_pending = 0;
    if (e9p_session_init(mem->sess, mem->fids, cfg->max_fids, &ec,
                         cfg->provider, cfg->provider_ctx) != E9P_OK)
        return -2;
    s->ready = 1;
    return 0;
}

/* Drop a waiting connection whose peer already closed. */
static void waiter_probe(e9p_net *s)
{
    if (s->waiter.fd >= 0 &&
        !s->cfg.ops.peer_alive(s->cfg.ops.user, s->waiter.fd))
        waiter_drop(s, "peer left while waiting", 0);
}

static void expire_deadlines(e9p_net *s)
{
    int d;
    if (s->conn.fd < 0)
        return;
    d = deadline_hit(s, now_ms(s));
    if (d != DL_NONE) {
        deadline_count(s, d);
        conn_close(s, deadline_name(d));
    }
}

void e9p_net_step(e9p_net *s)
{
    e9p_net_conn *c;
    if (!s || !s->ready)
        return;
    c = &s->conn;
    /* Deadlines first: a connection already late is closed before any of its
     * pending input is read, so late input has no effect. */
    expire_deadlines(s);
    admit_waiting(s);

    if (s->accept_paused && now_ms(s) >= s->accept_pause_until)
        s->accept_paused = 0;
    if (!s->accept_paused)
        do_accept(s);

    if (c->fd >= 0) {
        if (c->tx_off < c->tx_len) {
            /* A reply is queued: conn_flush judges every deadline with a
             * fresh clock before each send (R4). */
            int f;
            c->close_why = NULL;
            f = conn_flush(s);
            if (f < 0)
                conn_close(s, c->close_why ? c->close_why : "send error");
            else if (f == 0 && conn_serve(s) < 0)
                conn_close(s, c->close_why ? c->close_why : "closed");
        } else if (conn_serve(s) < 0) {
            conn_close(s, c->close_why ? c->close_why : "closed");
        }
    }
    waiter_probe(s);
    expire_deadlines(s);
    admit_waiting(s);
}

void e9p_net_wait_info(const e9p_net *s, e9p_net_wait *out)
{
    const e9p_net_conn *c = &s->conn;
    out->conn_fd = c->fd;
    out->conn_want_write = c->fd >= 0 && c->tx_off < c->tx_len;
    out->waiter_present = s->waiter.fd >= 0;
    out->listener_paused = s->accept_paused;
    out->timer_armed = s->accept_paused || s->waiter.fd >= 0 ||
                       (c->fd >= 0 && (c->rx_have > 0 ||
                                       c->tx_off < c->tx_len ||
                                       c->setup_armed));
}

void e9p_net_shutdown(e9p_net *s)
{
    if (!s || !s->ready)
        return;
    if (s->conn.fd >= 0)
        conn_close(s, "server shutdown");
    if (s->waiter.fd >= 0)
        waiter_drop(s, "server shutdown", 0);
    e9p_session_reset(s->mem.sess);
}

void e9p_net_stats_get(const e9p_net *s, e9p_net_stats *out)
{
    *out = s->st;
    out->waiting = s->waiter.fd >= 0 ? 1u : 0u;
    out->peak_fids = s->fid_peak;
    if (s->conn.fd >= 0) {
        unsigned p = e9p_session_fids_peak(s->mem.sess);
        if (p > out->peak_fids)
            out->peak_fids = p;
    }
}

int e9p_net_sockopts_last(const e9p_net *s, e9p_net_sockopt_report *out)
{
    if (!s->have_opts)
        return -1;
    *out = s->last_opts;
    return 0;
}

e9p_net_phase e9p_net_phase_of_active(const e9p_net *s)
{
    if (s->conn.fd < 0)
        return E9P_NET_PHASE_NEW;
    if (s->conn.established)
        return E9P_NET_PHASE_ESTABLISHED;
    return e9p_session_msize(s->mem.sess) ? E9P_NET_PHASE_NEGOTIATED
                                          : E9P_NET_PHASE_NEW;
}
