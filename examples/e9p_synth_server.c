/* SPDX-License-Identifier: MIT */
/* POSIX TCP server over the synthetic provider. See docs/linux-mount.md. */
#define _GNU_SOURCE
#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "synth.h"

static e9p_tcp_server *g_srv;
static synth *g_synth;

/* SIGUSR1 plays the part of a hardware event: it flips the "button". */
static void on_usr1(int sig)
{
    (void)sig;
    if (g_synth)
        g_synth->button = !g_synth->button;
}

static void on_signal(int sig)
{
    (void)sig;
    if (g_srv)
        e9p_tcp_stop(g_srv);
}

static void usage(const char *a0)
{
    fprintf(stderr,
            "usage: %s [options]\n"
            "  --bind ADDR        IPv4 address (default 127.0.0.1)\n"
            "  --port N           TCP port (default 5640)\n"
            "  --msize N          max frame size, >= 4096 (default 8192)\n"
            "  --fids N           fids per connection (default 64; 32 = reduced profile)\n"
            "  --conns N          simultaneous connections (default 1)\n"
            "  --waiting N        connections held while full (default 1)\n"
            "  --grace-ms N       how long a waiting connection is held (3000)\n"
            "  --setup-ms N       absolute budget from admission to the first Tattach (default 10000; 0 off)\n"
            "  --degraded-sockopts serve a connection even if a REQUIRED socket option fails\n"
            "  --keepalive I,N,C  idle s, interval s, count (default 30,5,3; 0 off)\n"
            "  --user-timeout MS  TCP_USER_TIMEOUT: drop a peer that leaves data unacked (0 off)\n"
            "  --no-length        provider without the length callback (old behaviour)\n"
            "  -v                 log every request and reply type\n",
            a0);
}

int main(int argc, char **argv)
{
    static synth sy;
    static e9p_provider prov;
    e9p_tcp_config cfg;
    e9p_tcp_stats st;
    struct sigaction sa;
    int i, err = 0;

    e9p_tcp_config_default(&cfg);
    prov = synth_provider;
    cfg.provider = &prov;
    cfg.provider_ctx = &sy;
    cfg.log = stderr;
    for (i = 1; i < argc; i++) {
        const char *a = argv[i];
        const char *v = (i + 1 < argc) ? argv[i + 1] : NULL;
        if (!strcmp(a, "--bind") && v) {
            cfg.bind_addr = v;
            i++;
        } else if (!strcmp(a, "--port") && v) {
            cfg.port = (uint16_t)atoi(v);
            i++;
        } else if (!strcmp(a, "--msize") && v) {
            cfg.msize_max = (uint32_t)strtoul(v, NULL, 10);
            i++;
        } else if (!strcmp(a, "--fids") && v) {
            cfg.max_fids = (uint16_t)atoi(v);
            i++;
        } else if (!strcmp(a, "--conns") && v) {
            cfg.max_conns = (unsigned)atoi(v);
            i++;
        } else if (!strcmp(a, "--waiting") && v) {
            cfg.max_waiting = (unsigned)atoi(v);
            i++;
        } else if (!strcmp(a, "--grace-ms") && v) {
            cfg.grace_ms = (uint32_t)strtoul(v, NULL, 10);
            i++;
        } else if (!strcmp(a, "--setup-ms") && v) {
            cfg.setup_timeout_ms = (uint32_t)strtoul(v, NULL, 10);
            i++;
        } else if (!strcmp(a, "--degraded-sockopts")) {
            cfg.allow_degraded_sockopts = 1;
        } else if (!strcmp(a, "--keepalive") && v) {
            unsigned x = 0, y = 0, z = 0;
            if (sscanf(v, "%u,%u,%u", &x, &y, &z) < 1) {
                usage(argv[0]);
                return 2;
            }
            cfg.keepalive_idle_s = x;
            cfg.keepalive_intvl_s = y;
            cfg.keepalive_cnt = z;
            i++;
        } else if (!strcmp(a, "--user-timeout") && v) {
            cfg.user_timeout_ms = (uint32_t)strtoul(v, NULL, 10);
            i++;
        } else if (!strcmp(a, "--no-length")) {
            prov.length = NULL;
        } else if (!strcmp(a, "-v")) {
            cfg.log_level = 1;
        } else {
            usage(argv[0]);
            return 2;
        }
    }
    synth_init(&sy);
    g_srv = e9p_tcp_create(&cfg, &err);
    if (!g_srv) {
        fprintf(stderr, "cannot start: %s\n", strerror(err));
        return 1;
    }
    sy.srv = g_srv;
    g_synth = &sy;
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = on_signal;
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGTERM, &sa, NULL);
    sa.sa_handler = on_usr1;
    sigaction(SIGUSR1, &sa, NULL);
    fprintf(stderr,
            "listening on %s:%u server_max_msize=%u fids=%u conns=%u waiting=%u "
            "grace=%ums setup=%ums frame_timeout=%ums\n",
            cfg.bind_addr, (unsigned)e9p_tcp_port(g_srv),
            (unsigned)cfg.msize_max, (unsigned)cfg.max_fids, cfg.max_conns,
            cfg.max_waiting, (unsigned)cfg.grace_ms,
            (unsigned)cfg.setup_timeout_ms, (unsigned)cfg.frame_timeout_ms);
    e9p_tcp_run(g_srv);
    e9p_tcp_stats_get(g_srv, &st);
    fprintf(stderr,
            "stopping: accepted=%llu rejected=%llu evicted=%llu frames=%llu "
            "drops=%llu timeouts=%llu setup_timeouts=%llu partial_sends=%llu "
            "peak_fids=%u sockopt_failed(required=%llu optional=%llu "
            "refused=%llu degraded=%llu) opens=%llu clunks=%llu\n",
            (unsigned long long)st.accepted, (unsigned long long)st.rejected,
            (unsigned long long)st.evicted, (unsigned long long)st.frames,
            (unsigned long long)st.drops, (unsigned long long)st.timeouts,
            (unsigned long long)st.setup_timeouts,
            (unsigned long long)st.partial_sends, st.peak_fids,
            (unsigned long long)st.sockopt_required_failed,
            (unsigned long long)st.sockopt_optional_failed,
            (unsigned long long)st.sockopt_refused,
            (unsigned long long)st.sockopt_degraded,
            (unsigned long long)sy.opens, (unsigned long long)sy.clunks);
    e9p_tcp_destroy(g_srv);
    fprintf(stderr, "after shutdown: opens=%llu clunks=%llu\n",
            (unsigned long long)sy.opens, (unsigned long long)sy.clunks);
    return 0;
}
