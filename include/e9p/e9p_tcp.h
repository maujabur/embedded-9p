/* SPDX-License-Identifier: MIT */
/*
 * e9p_tcp.h - POSIX TCP transport for the portable 9P core (issue #2).
 *
 * One thread, one poll() loop, non-blocking sockets. Each admitted
 * connection owns a session, an rx buffer and a tx buffer of msize_max
 * bytes, all allocated once in e9p_tcp_create(); nothing is allocated while
 * serving. Limits are explicit: max_conns, max_waiting, msize_max, max_fids.
 *
 * Contract with the core: docs/transport.md section 1. Admission policy:
 * docs/transport.md section 3 (default REJECT_NEW with a grace period, and a
 * hook for other policies).
 *
 * This file is POSIX/Linux only; it is not part of the portable core.
 */
#ifndef E9P_TCP_H
#define E9P_TCP_H

#include <stdio.h>
#include <sys/socket.h>

#include "e9p/e9p.h"

#ifdef __cplusplus
extern "C" {
#endif

#define E9P_TCP_MAX_CONNS 16u   /* hard upper bound for max_conns   */
#define E9P_TCP_MAX_WAITING 8u  /* hard upper bound for max_waiting */

typedef struct e9p_tcp_server e9p_tcp_server;

/* What the admission hook sees about each active connection. */
typedef struct e9p_tcp_conn_info {
    int slot;
    uint32_t idle_ms;  /* time since the last byte received or sent */
    uint32_t age_ms;   /* time since admission                      */
    struct sockaddr_storage peer;
    socklen_t peer_len;
} e9p_tcp_conn_info;

typedef enum e9p_admit {
    E9P_ADMIT_HOLD = 0, /* keep waiting (until grace_ms expires)        */
    E9P_ADMIT_REJECT,   /* close the new connection now                 */
    E9P_ADMIT_EVICT     /* close active connection *evict_slot, admit   */
} e9p_admit;

/* Called while the connection table is full, for each waiting connection,
 * on every loop iteration. `active` has n_active entries. Without a hook the
 * policy is REJECT_NEW + grace: HOLD until grace_ms, then reject. */
typedef e9p_admit (*e9p_admit_fn)(void *user, const struct sockaddr *peer,
                                  socklen_t peer_len, uint32_t waited_ms,
                                  const e9p_tcp_conn_info *active,
                                  unsigned n_active, int *evict_slot);

typedef struct e9p_tcp_config {
    const char *bind_addr;  /* IPv4 dotted quad; NULL -> "127.0.0.1"      */
    uint16_t port;          /* 0 -> ephemeral (see e9p_tcp_port)          */
    const e9p_provider *provider;
    void *provider_ctx;
    uint32_t msize_max;     /* >= 4096 for Linux                          */
    uint16_t max_fids;      /* per connection                             */
    unsigned max_conns;     /* 1..E9P_TCP_MAX_CONNS                       */
    unsigned max_waiting;   /* 0..E9P_TCP_MAX_WAITING                     */
    uint32_t grace_ms;      /* how long a waiting connection is held      */
    uint32_t frame_timeout_ms; /* partial frame: first byte to last; 0=off */
    uint32_t send_timeout_ms;  /* reply not draining; 0=off               */
    /* TCP keepalive on accepted sockets; idle 0 disables. */
    uint32_t keepalive_idle_s, keepalive_intvl_s, keepalive_cnt;
    /* TCP_USER_TIMEOUT (Linux): close a connection whose sent data stays
     * unacknowledged this long. Keepalive only probes an IDLE connection; with
     * data in flight the kernel retransmits for about 15 minutes instead.
     * 0 = system default. lwIP has no equivalent option. */
    uint32_t user_timeout_ms;
    /* Test aid: shrink socket buffers (0 = system default). */
    int sndbuf, rcvbuf;
    e9p_admit_fn admit;     /* optional */
    void *admit_user;
    FILE *log;              /* NULL = silent */
    int log_level;          /* 0 events, 1 + every request/reply type     */
} e9p_tcp_config;

typedef struct e9p_tcp_stats {
    uint64_t accepted;      /* connections admitted                       */
    uint64_t rejected;      /* refused: no room, grace expired, hook      */
    uint64_t evicted;       /* active connections closed by the hook      */
    uint64_t closed;        /* active connections ended (any reason)      */
    uint64_t frames;        /* requests handled                           */
    uint64_t bytes_rx, bytes_tx;
    uint64_t drops;         /* core returned E9P_DROP or bad framing      */
    uint64_t timeouts;      /* frame or send timeouts                     */
    uint64_t partial_sends; /* replies that needed more than one send()   */
    unsigned active, waiting;
    unsigned peak_active;
    unsigned peak_fids;     /* highest fid count seen on any session      */
} e9p_tcp_stats;

/* Fill with safe defaults: 127.0.0.1:5640, msize 8192, 64 fids (32 is the
 * reduced profile), 1 connection,
 * 1 waiting, 3 s grace, 5 s frame timeout, 10 s send timeout, keepalive
 * 30/5/3. The caller sets `provider`. */
void e9p_tcp_config_default(e9p_tcp_config *cfg);

/* Create the listening socket and all per-connection storage. Returns NULL
 * on failure and stores an errno value (or EINVAL for bad config / tree) in
 * *err when err != NULL. */
e9p_tcp_server *e9p_tcp_create(const e9p_tcp_config *cfg, int *err);

/* Bound port (useful with port 0). */
uint16_t e9p_tcp_port(const e9p_tcp_server *srv);

/* One iteration: wait up to timeout_ms for events and process them. Returns
 * 0, or -1 if the server was stopped. */
int e9p_tcp_run_once(e9p_tcp_server *srv, int timeout_ms);

/* Loop until e9p_tcp_stop(). */
void e9p_tcp_run(e9p_tcp_server *srv);

/* Async-signal-safe. */
void e9p_tcp_stop(e9p_tcp_server *srv);

void e9p_tcp_stats_get(const e9p_tcp_server *srv, e9p_tcp_stats *out);

/* Reset every session (providers see clunk) and close every socket. */
void e9p_tcp_destroy(e9p_tcp_server *srv);

#ifdef __cplusplus
}
#endif

#endif /* E9P_TCP_H */
