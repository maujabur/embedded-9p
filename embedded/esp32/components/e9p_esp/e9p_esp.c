/* SPDX-License-Identifier: MIT */
/*
 * ESP-IDF adapter: lwIP socket ops for the connection engine, one static
 * task, one select() loop. All policy (deadlines, admission, back-pressure,
 * option classification) lives in embedded/net/e9p_net.c and is tested on
 * the host; this file only translates between lwIP and the ops table.
 *
 * Facts checked in the SDK sources (ESP-IDF v5.5.6 and v6.0.2, identical in
 * both): lwip/src/api/sockets.c implements setsockopt/getsockopt for
 * TCP_NODELAY, TCP_KEEPIDLE, TCP_KEEPINTVL and TCP_KEEPCNT (guarded by
 * LWIP_TCP_KEEPALIVE, which esp-idf's lwipopts.h sets to 1) and SO_KEEPALIVE.
 * They return EINVAL on a LISTENING socket, so they are applied to accepted
 * sockets only. There is no TCP_USER_TIMEOUT. MSG_NOSIGNAL is defined but
 * unimplemented, so it is not used (there are no signals).
 */
#include "e9p_esp.h"

#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <sys/select.h>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_task_wdt.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "lwip/sockets.h"

#define TAG "e9p"

#define MSIZE CONFIG_E9P_MSIZE_MAX
#define NFIDS CONFIG_E9P_MAX_FIDS
#define LISTEN_BACKLOG 4

/* ---- static storage: the whole footprint is fixed at build time -------- */

static e9p_net g_net;
static e9p_session g_sess;
static e9p_fid g_fids[NFIDS];
static uint8_t g_rx[MSIZE] __attribute__((aligned(4)));
static uint8_t g_tx[MSIZE] __attribute__((aligned(4)));
static StaticTask_t g_tcb;
static StackType_t g_stack[CONFIG_E9P_TASK_STACK] __attribute__((aligned(16)));

static int g_lfd = -1;
static SemaphoreHandle_t g_snap_lock;
static StaticSemaphore_t g_snap_lock_buf;
static e9p_net_stats g_snap; /* copy published by the server task */
static int g_started;
static e9p_esp_config g_user;

/* ---- ops: lwIP socket API ---------------------------------------------- */

static uint64_t op_now(void *u)
{
    (void)u;
    return (uint64_t)esp_timer_get_time() / 1000u;
}

static int set_nonblocking(int fd)
{
    int fl = fcntl(fd, F_GETFL, 0);
    if (fl < 0)
        return -1;
    return fcntl(fd, F_SETFL, fl | O_NONBLOCK);
}

static int op_accept(void *u, int *fd, e9p_net_peer *peer, int *native)
{
    struct sockaddr_in sa;
    socklen_t sl = sizeof sa;
    int c;
    (void)u;
    c = accept(g_lfd, (struct sockaddr *)&sa, &sl);
    if (c < 0) {
        if (errno == EAGAIN || errno == EWOULDBLOCK)
            return 0;
        *native = errno;
        return -1;
    }
    /* select() cannot watch a descriptor beyond FD_SETSIZE; the non-blocking
     * mode is required by the engine. Either failure drops this one socket
     * and pauses the listener briefly (engine accept-error path). */
    if (c >= FD_SETSIZE || set_nonblocking(c) < 0) {
        *native = c >= FD_SETSIZE ? EMFILE : errno;
        close(c);
        return -1;
    }
    *fd = c;
    memset(peer, 0, sizeof *peer);
    if (sl >= sizeof(struct sockaddr_in) && sa.sin_family == AF_INET) {
        uint32_t a = ntohl(sa.sin_addr.s_addr);
        peer->addr[0] = (uint8_t)(a >> 24);
        peer->addr[1] = (uint8_t)(a >> 16);
        peer->addr[2] = (uint8_t)(a >> 8);
        peer->addr[3] = (uint8_t)a;
        peer->port = ntohs(sa.sin_port);
    }
    return 1;
}

static long classify(int e, int *native)
{
    *native = e;
    if (e == EAGAIN || e == EWOULDBLOCK)
        return E9P_NET_AGAIN;
    if (e == EINTR)
        return E9P_NET_INTR;
    return E9P_NET_FAIL;
}

static long op_recv(void *u, int fd, void *buf, size_t len, int *native)
{
    ssize_t n;
    (void)u;
    n = recv(fd, buf, len, 0);
    if (n >= 0)
        return (long)n;
    return classify(errno, native);
}

static long op_send(void *u, int fd, const void *buf, size_t len, int *native)
{
    ssize_t n;
    (void)u;
    /* Bytes accepted into the lwIP send buffer. Not an acknowledgement. */
    n = send(fd, buf, len, 0);
    if (n > 0)
        return (long)n;
    if (n == 0)
        return E9P_NET_AGAIN;
    return classify(errno, native);
}

static int op_peer_alive(void *u, int fd)
{
    char b;
    ssize_t r;
    (void)u;
    r = recv(fd, &b, 1, MSG_PEEK | MSG_DONTWAIT);
    if (r == 0)
        return 0; /* orderly close */
    if (r < 0 && errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR)
        return 0; /* reset or other failure */
    return 1;
}

/* Returns 0 if the option exists for this SDK, else sets level/name. */
static int map_opt(e9p_net_opt o, int *level, int *name)
{
    switch (o) {
    case E9P_NET_OPT_NODELAY:   *level = IPPROTO_TCP; *name = TCP_NODELAY;   return 0;
    case E9P_NET_OPT_KEEPALIVE: *level = SOL_SOCKET;  *name = SO_KEEPALIVE;   return 0;
#ifdef TCP_KEEPIDLE
    case E9P_NET_OPT_KEEPIDLE:  *level = IPPROTO_TCP; *name = TCP_KEEPIDLE;   return 0;
#endif
#ifdef TCP_KEEPINTVL
    case E9P_NET_OPT_KEEPINTVL: *level = IPPROTO_TCP; *name = TCP_KEEPINTVL;  return 0;
#endif
#ifdef TCP_KEEPCNT
    case E9P_NET_OPT_KEEPCNT:   *level = IPPROTO_TCP; *name = TCP_KEEPCNT;    return 0;
#endif
    default: return -1;
    }
}

static int op_setopt(void *u, int fd, e9p_net_opt o, int value, int *native)
{
    int level = 0, name = 0;
    (void)u;
    if (map_opt(o, &level, &name) != 0)
        return E9P_NET_NOTSUP;
    if (setsockopt(fd, level, name, &value, sizeof value) == 0)
        return 0;
    *native = errno;
    return errno == ENOPROTOOPT || errno == ENOTSUP || errno == EOPNOTSUPP
               ? E9P_NET_NOTSUP : E9P_NET_FAIL;
}

static int op_getopt(void *u, int fd, e9p_net_opt o, int *value)
{
    int level = 0, name = 0, v = 0;
    socklen_t l = sizeof v;
    (void)u;
    if (map_opt(o, &level, &name) != 0)
        return E9P_NET_NOTSUP;
    if (getsockopt(fd, level, name, &v, &l) != 0)
        return E9P_NET_FAIL;
    *value = v;
    return 0;
}

static void op_close(void *u, int fd)
{
    (void)u;
    close(fd);
}

static void op_log(void *u, const char *fmt, va_list ap)
{
    char line[160];
    (void)u;
    vsnprintf(line, sizeof line, fmt, ap);
    ESP_LOGI(TAG, "%s", line);
}

/* ---- diagnostics for the B02 measurement ------------------------------- */

static void diag(const char *why)
{
    e9p_net_stats st;
    e9p_net_stats_get(&g_net, &st);
    /* uxTaskGetStackHighWaterMark is in BYTES in ESP-IDF's FreeRTOS: the
     * smallest amount of stack that was ever free, not the usage. */
    ESP_LOGI(TAG, "diag(%s) stack_min_free=%u of %u heap_free=%u heap_min=%u "
             "heap_largest=%u", why,
             (unsigned)uxTaskGetStackHighWaterMark(NULL),
             (unsigned)CONFIG_E9P_TASK_STACK,
             (unsigned)esp_get_free_internal_heap_size(),
             (unsigned)esp_get_minimum_free_heap_size(),
             (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL));
    ESP_LOGI(TAG, "diag(%s) active=%u waiting=%u accepted=%u rejected=%u "
             "frames=%u timeouts=%u drops=%u queued=%u rx=%u peak_fids=%u",
             why, st.active, st.waiting, (unsigned)st.accepted,
             (unsigned)st.rejected, (unsigned)st.frames,
             (unsigned)st.timeouts, (unsigned)st.drops,
             (unsigned)st.bytes_queued, (unsigned)st.bytes_rx, st.peak_fids);
#if configGENERATE_RUN_TIME_STATS && configUSE_TRACE_FACILITY
    {
        /* Cumulative run-time counters per task; the CPU share of an
         * interval is the difference between two lines. Bounded array. */
        static TaskStatus_t ts[16];
        uint32_t total = 0;
        UBaseType_t n = uxTaskGetSystemState(ts, 16, &total);
        UBaseType_t i;
        if (n == 0)
            ESP_LOGW(TAG, "diag: more than 16 tasks, run-time stats skipped");
        for (i = 0; i < n; i++)
            ESP_LOGI(TAG, "diag(%s) cpu task=%s run=%u total=%u", why,
                     ts[i].pcTaskName, (unsigned)ts[i].ulRunTimeCounter,
                     (unsigned)total);
    }
#endif
}

/* Only the server task reads the engine. Other tasks read this copy, which is
 * replaced under a mutex, so they never see a torn 64-bit counter. */
static void publish_stats(void)
{
    e9p_net_stats st;
    e9p_net_stats_get(&g_net, &st);
    if (xSemaphoreTake(g_snap_lock, 0) == pdTRUE) { /* never block the loop */
        g_snap = st;
        xSemaphoreGive(g_snap_lock);
    }
}

/* ---- the server task --------------------------------------------------- */

static void server_task(void *arg)
{
    uint64_t next_diag;
    uint64_t closed_seen = 0;
    int wdt = 0;
    (void)arg;

    if (esp_task_wdt_add(NULL) == ESP_OK)
        wdt = 1;
    else
        ESP_LOGW(TAG, "task watchdog subscription failed; running without it");
    next_diag = op_now(NULL) + (uint64_t)CONFIG_E9P_DIAG_PERIOD_S * 1000u;

    for (;;) {
        e9p_net_wait w;
        fd_set rd, wr;
        struct timeval tv;
        int maxfd = -1, rc;
        uint32_t wait_ms;

        e9p_net_step(&g_net);
        publish_stats();
        if (g_user.loop_hook)
            g_user.loop_hook(g_user.hook_ctx);
        if (wdt)
            esp_task_wdt_reset();

        if (CONFIG_E9P_DIAG_PERIOD_S) {
            e9p_net_stats st;
            uint64_t now = op_now(NULL);
            e9p_net_stats_get(&g_net, &st);
            if (st.closed != closed_seen) {
                closed_seen = st.closed;
                diag("close");
            } else if (now >= next_diag) {
                diag("period");
            }
            if (now >= next_diag)
                next_diag = now + (uint64_t)CONFIG_E9P_DIAG_PERIOD_S * 1000u;
        }

        e9p_net_wait_info(&g_net, &w);
        FD_ZERO(&rd);
        FD_ZERO(&wr);
        if (!w.listener_paused) {
            FD_SET(g_lfd, &rd);
            maxfd = g_lfd;
        }
        if (w.conn_fd >= 0) {
            FD_SET(w.conn_fd, w.conn_want_write ? &wr : &rd);
            if (w.conn_fd > maxfd)
                maxfd = w.conn_fd;
        }
        /* The waiting connection is NOT watched: its queued Tversion keeps
         * it readable, so select() would return at once for the whole grace
         * period. The engine probes it on every step instead, and a waiter
         * keeps timer_armed set, so steps come at least every 100 ms. */
        wait_ms = w.timer_armed ? E9P_NET_TICK_MS : CONFIG_E9P_IDLE_POLL_MS;
        if (wait_ms > CONFIG_E9P_IDLE_POLL_MS)
            wait_ms = CONFIG_E9P_IDLE_POLL_MS;
        tv.tv_sec = (time_t)(wait_ms / 1000u);
        tv.tv_usec = (suseconds_t)((wait_ms % 1000u) * 1000u);
        rc = select(maxfd + 1, &rd, &wr, NULL, &tv);
        if (rc < 0 && errno != EINTR) {
            ESP_LOGE(TAG, "select failed: errno %d", errno);
            vTaskDelay(1); /* never spin */
        }
    }
}

/* ---- public API -------------------------------------------------------- */

static esp_err_t open_listener(void)
{
    struct sockaddr_in a;
    int one = 1;
    int fd = socket(AF_INET, SOCK_STREAM, IPPROTO_IP);
    if (fd < 0) {
        ESP_LOGE(TAG, "socket: errno %d", errno);
        return ESP_FAIL;
    }
    if (setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one) != 0)
        ESP_LOGW(TAG, "SO_REUSEADDR failed: errno %d", errno);
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_ANY);
    a.sin_port = htons(CONFIG_E9P_PORT);
    if (bind(fd, (struct sockaddr *)&a, sizeof a) != 0 ||
        listen(fd, LISTEN_BACKLOG) != 0 || set_nonblocking(fd) != 0 ||
        fd >= FD_SETSIZE) {
        ESP_LOGE(TAG, "listener setup failed: errno %d", errno);
        close(fd);
        return ESP_FAIL;
    }
    g_lfd = fd;
    return ESP_OK;
}

esp_err_t e9p_esp_start(const e9p_esp_config *cfg)
{
    e9p_net_config nc;
    e9p_net_mem nm;
    TaskHandle_t th;

    if (!cfg || !cfg->provider)
        return ESP_ERR_INVALID_ARG;
    if (g_started)
        return ESP_ERR_INVALID_STATE;

    memset(&nc, 0, sizeof nc);
    nc.provider = cfg->provider;
    nc.provider_ctx = cfg->provider_ctx;
    nc.msize_max = MSIZE;
    nc.max_fids = NFIDS;
    nc.max_waiting = E9P_NET_MAX_WAITING;
    nc.grace_ms = CONFIG_E9P_GRACE_MS;
    nc.frame_timeout_ms = CONFIG_E9P_FRAME_TIMEOUT_MS;
    nc.setup_timeout_ms = CONFIG_E9P_SETUP_TIMEOUT_MS;
    nc.send_timeout_ms = CONFIG_E9P_SEND_TIMEOUT_MS;
    nc.keepalive_idle_s = CONFIG_E9P_KEEPALIVE_IDLE_S;
    nc.keepalive_intvl_s = CONFIG_E9P_KEEPALIVE_INTVL_S;
    nc.keepalive_cnt = CONFIG_E9P_KEEPALIVE_CNT;
#ifdef CONFIG_E9P_ALLOW_DEGRADED_SOCKOPTS
    nc.allow_degraded_sockopts = 1;
#endif
#ifdef CONFIG_E9P_LOG_REQUESTS
    nc.log_level = 1;
#endif
    nc.ops.now_ms = op_now;
    nc.ops.accept = op_accept;
    nc.ops.recv = op_recv;
    nc.ops.send = op_send;
    nc.ops.peer_alive = op_peer_alive;
    nc.ops.setopt = op_setopt;
    nc.ops.getopt = op_getopt;
    nc.ops.close = op_close;
    nc.ops.log = op_log;
    nm.sess = &g_sess;
    nm.fids = g_fids;
    nm.rx = g_rx;
    nm.tx = g_tx;
    if (e9p_net_init(&g_net, &nc, &nm) != 0) {
        ESP_LOGE(TAG, "engine init failed (bad configuration or resource tree)");
        return ESP_ERR_INVALID_STATE;
    }
    g_user = *cfg;
    g_snap_lock = xSemaphoreCreateMutexStatic(&g_snap_lock_buf);
    if (open_listener() != ESP_OK)
        return ESP_FAIL;

    th = xTaskCreateStaticPinnedToCore(server_task, "e9p", sizeof g_stack, NULL,
                                       CONFIG_E9P_TASK_PRIORITY, g_stack,
                                       &g_tcb, tskNO_AFFINITY);
    if (!th) {
        close(g_lfd);
        g_lfd = -1;
        return ESP_FAIL;
    }
    g_started = 1;
    ESP_LOGI(TAG, "listening on tcp/%d: msize %d, %d fids, 1 active + 1 waiting",
             CONFIG_E9P_PORT, MSIZE, NFIDS);
    return ESP_OK;
}

esp_err_t e9p_esp_get_stats(e9p_net_stats *out)
{
    if (!out)
        return ESP_ERR_INVALID_ARG;
    if (!g_started)
        return ESP_ERR_INVALID_STATE;
    if (xSemaphoreTake(g_snap_lock, pdMS_TO_TICKS(50)) != pdTRUE)
        return ESP_ERR_TIMEOUT;
    *out = g_snap;
    xSemaphoreGive(g_snap_lock);
    return ESP_OK;
}
