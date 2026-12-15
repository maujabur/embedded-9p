/* SPDX-License-Identifier: MIT */
/*
 * e9p_net.h - socket-agnostic, allocation-free connection engine for the
 * embedded 9P server (M003-A).
 *
 * It reproduces the connection semantics of the POSIX transport
 * (src/posix/e9p_tcp.c, docs/transport.md) for a target with one active
 * connection and one waiting connection, but it never calls a socket API:
 * every system interaction goes through `e9p_net_ops`. The ESP-IDF adapter
 * binds the ops to the lwIP socket API; the host tests bind them to a
 * scripted fake, so the policy (deadlines, admission, back-pressure, socket
 * option classification) is tested without a device and without a network.
 *
 * Not part of the portable core: it sits next to it and depends only on
 * e9p.h and the C library (string.h, stdarg.h). No ESP-IDF, no POSIX, no
 * heap. All memory is supplied by the caller (e9p_net_mem), so the footprint
 * is a compile-time constant of the firmware.
 *
 * THREADING: single threaded. e9p_net_step() and every provider callback run
 * on the caller's task. Provider callbacks must not block (docs/transport.md
 * section 6): a slow callback delays every deadline.
 *
 * "Sent" means ACCEPTED BY THE LOCAL TCP SEND BUFFER, not acknowledged by the
 * peer. lwIP's socket API does not tell the application when data was
 * acknowledged and has no TCP_USER_TIMEOUT. `send_timeout_ms` bounds only a
 * reply that cannot even be queued; a reply queued but never acknowledged is
 * bounded by lwIP's own retransmission limit (CONFIG_LWIP_TCP_MAXRTX), not by
 * this engine. See docs/esp32.md.
 */
#ifndef E9P_NET_H
#define E9P_NET_H

#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>

#include "e9p/e9p.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Hard bounds of this engine (the target profile: 1 active, 1 waiting). */
#define E9P_NET_MAX_WAITING 1u
#define E9P_NET_ACCEPTS_PER_TURN 4  /* accept() calls per step               */
#define E9P_NET_FRAMES_PER_TURN 16  /* frames served per step                */
#define E9P_NET_TICK_MS 100u        /* longest sleep while a timer is armed  */
#define E9P_NET_ACCEPT_PAUSE_MS 100u /* listener rest after a failing accept */

/* Socket options the engine may ask for. */
typedef enum e9p_net_opt {
    E9P_NET_OPT_NODELAY = 0,  /* OPTIONAL */
    E9P_NET_OPT_KEEPALIVE,    /* REQUIRED when keepalive_idle_s != 0 */
    E9P_NET_OPT_KEEPIDLE,     /* seconds; REQUIRED when configured   */
    E9P_NET_OPT_KEEPINTVL,    /* seconds; REQUIRED when configured   */
    E9P_NET_OPT_KEEPCNT,      /* REQUIRED when configured            */
    E9P_NET_OPT__COUNT
} e9p_net_opt;

/* Result classes of the I/O ops (negative return values). `*native` receives
 * the platform's own error number, for logging only. */
enum {
    E9P_NET_AGAIN = -1,  /* would block; try later                       */
    E9P_NET_INTR = -2,   /* interrupted; retry                           */
    E9P_NET_NOTSUP = -3, /* option or operation not available            */
    E9P_NET_FAIL = -4    /* any other failure                            */
};

typedef struct e9p_net_peer {
    uint8_t addr[4];  /* IPv4 only */
    uint16_t port;
} e9p_net_peer;

/* Everything the engine needs from the platform. All members except `log`
 * are required. `fd` values are opaque non-negative integers owned by the
 * platform; the engine only passes them back. */
typedef struct e9p_net_ops {
    void *user;
    /* Monotonic milliseconds. Read at the moment a timestamp is needed. */
    uint64_t (*now_ms)(void *user);
    /* 1: a connection was accepted (*fd, *peer set; the socket is already
     * non-blocking). 0: nothing pending. -1: failure (*native set); the
     * pending connection stays queued, so the engine pauses the listener. */
    int (*accept)(void *user, int *fd, e9p_net_peer *peer, int *native);
    /* >0 bytes read, 0 orderly close by the peer, <0 e9p_net result class. */
    long (*recv)(void *user, int fd, void *buf, size_t len, int *native);
    /* >0 bytes accepted by the local send buffer, <0 result class. Never
     * means "acknowledged". 0 is not returned for len > 0. */
    long (*send)(void *user, int fd, const void *buf, size_t len, int *native);
    /* Waiting connection probe that consumes nothing: 1 still there,
     * 0 gone (closed or reset). */
    int (*peer_alive)(void *user, int fd);
    /* 0 or a negative result class (E9P_NET_NOTSUP, E9P_NET_FAIL). */
    int (*setopt)(void *user, int fd, e9p_net_opt opt, int value, int *native);
    /* 0 and *value set, or a negative result class. */
    int (*getopt)(void *user, int fd, e9p_net_opt opt, int *value);
    void (*close)(void *user, int fd);
    /* Optional. One line, no trailing newline. Never receives secrets. */
    void (*log)(void *user, const char *fmt, va_list ap);
} e9p_net_ops;

typedef struct e9p_net_config {
    const e9p_provider *provider;
    void *provider_ctx;
    uint32_t msize_max;      /* >= 4096 for Linux; rx and tx are this big   */
    uint16_t max_fids;
    unsigned max_waiting;    /* 0..E9P_NET_MAX_WAITING                       */
    uint32_t grace_ms;       /* a waiting connection is held this long       */
    uint32_t frame_timeout_ms; /* first byte to last byte of one frame; 0=off */
    /* ABSOLUTE budget from admission until the first Tattach. 0 = off, which
     * lets a silent peer hold the only slot: trusted bench only. */
    uint32_t setup_timeout_ms;
    uint32_t send_timeout_ms;  /* reply not draining into the send buffer; 0=off */
    uint32_t keepalive_idle_s, keepalive_intvl_s, keepalive_cnt; /* idle 0=off */
    /* A REQUIRED option that fails refuses the connection unless this is set,
     * in which case it is served, counted and logged as DEGRADED. */
    int allow_degraded_sockopts;
    int log_level;           /* 0 events, 1 + every request/reply type       */
    e9p_net_ops ops;
} e9p_net_config;

/* Caller-owned storage. `sess` and `fids` must be ordinary typed objects
 * (static is fine), `fids` has at least cfg.max_fids entries, `rx` and `tx`
 * at least cfg.msize_max bytes each. */
typedef struct e9p_net_mem {
    e9p_session *sess;
    e9p_fid *fids;
    uint8_t *rx, *tx;
} e9p_net_mem;

typedef enum e9p_net_phase {
    E9P_NET_PHASE_NEW = 0,
    E9P_NET_PHASE_NEGOTIATED,
    E9P_NET_PHASE_ESTABLISHED
} e9p_net_phase;

typedef struct e9p_net_stats {
    uint64_t accepted, rejected, closed;
    uint64_t frames;
    uint64_t bytes_rx;
    uint64_t bytes_queued;     /* accepted by the local send buffer (NOT acked) */
    uint64_t drops;            /* core returned E9P_DROP or bad framing        */
    uint64_t timeouts;         /* every deadline closure                       */
    uint64_t setup_timeouts;   /* subset of timeouts                           */
    uint64_t renegotiations;
    uint64_t accept_errors;
    uint64_t accept_budget_hits;
    uint64_t sockopt_required_failed, sockopt_optional_failed;
    uint64_t sockopt_refused, sockopt_degraded, sockopt_readback_failed;
    uint64_t partial_sends;
    unsigned active, waiting, peak_active;
    unsigned peak_fids;
} e9p_net_stats;

/* Effective options of the most recently tuned socket, as read back. -1 =
 * could not be read. Same meaning as e9p_tcp_sockopt_report. */
typedef struct e9p_net_sockopt_report {
    int nodelay, keepalive, keepidle_s, keepintvl_s, keepcnt;
    unsigned required_failed, optional_failed, readback_failed;
    int degraded, refused;
} e9p_net_sockopt_report;

/* What the adapter must wait on between steps. fd -1 = none. */
typedef struct e9p_net_wait {
    int conn_fd;         /* active connection, or -1                        */
    int conn_want_write; /* reply pending: wait for writable, not readable  */
    /* A connection is waiting. Do NOT select() on it: its queued Tversion
     * keeps it readable and a loop that waits for readability would spin
     * through the whole grace period. The engine probes it on every step
     * (at most E9P_NET_TICK_MS apart while timer_armed). */
    int waiter_present;
    int listener_paused; /* do not watch the listener (accept failed)       */
    int timer_armed;     /* a deadline is running: sleep at most TICK_MS    */
} e9p_net_wait;

/* Engine state. Fields are private; the layout is public only so the caller
 * can place it in static storage. */
typedef struct e9p_net_conn {
    int fd; /* -1 = free */
    uint32_t rx_have, rx_need;
    size_t tx_len, tx_off;
    uint64_t t_admit, t_last_io, t_frame_start, t_tx_progress, t_setup;
    uint8_t setup_armed, established;
    const char *close_why;
    e9p_net_peer peer;
} e9p_net_conn;

typedef struct e9p_net_waiter {
    int fd; /* -1 = none */
    uint64_t t_start;
    e9p_net_peer peer;
} e9p_net_waiter;

typedef struct e9p_net {
    e9p_net_config cfg;
    e9p_net_mem mem;
    e9p_net_conn conn;
    e9p_net_waiter waiter;
    e9p_net_stats st;
    e9p_net_sockopt_report last_opts;
    int have_opts;
    uint64_t accept_pause_until;
    int accept_paused;
    unsigned fid_peak;
    int ready;
} e9p_net;

/* Validate the configuration, initialise the session and the engine. Returns
 * 0, or a negative e9p_status-like code: -1 bad argument (NULL, missing op,
 * msize below E9P_MSIZE_MIN, max_fids 0, max_waiting too large, keepalive
 * value above INT32_MAX), -2 the session or the resource tree was rejected.
 * No allocation, no I/O. */
int e9p_net_init(e9p_net *s, const e9p_net_config *cfg, const e9p_net_mem *mem);

/* One non-blocking iteration, bounded work: expire deadlines, admit, accept
 * (at most E9P_NET_ACCEPTS_PER_TURN calls), serve the active connection (at
 * most E9P_NET_FRAMES_PER_TURN frames), probe the waiting connection, expire
 * again. The adapter calls it after each wait and at least every
 * E9P_NET_TICK_MS while `timer_armed`. */
void e9p_net_step(e9p_net *s);

void e9p_net_wait_info(const e9p_net *s, e9p_net_wait *out);

/* Reset the session (provider clunk for every open fid) and close every
 * socket the engine holds. The listener belongs to the adapter. */
void e9p_net_shutdown(e9p_net *s);

void e9p_net_stats_get(const e9p_net *s, e9p_net_stats *out);
int e9p_net_sockopts_last(const e9p_net *s, e9p_net_sockopt_report *out);
e9p_net_phase e9p_net_phase_of_active(const e9p_net *s); /* NEW if none */

#ifdef __cplusplus
}
#endif

#endif /* E9P_NET_H */
