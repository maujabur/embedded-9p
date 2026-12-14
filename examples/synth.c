/* SPDX-License-Identifier: MIT */
#define _GNU_SOURCE
#include "synth.h"

#include <stdio.h>
#include <string.h>
#include <time.h>

#define DIR_RX (E9P_DMDIR | 0555)

static const e9p_node nodes[] = {
    [SYNTH_ROOT]    = {"/",       DIR_RX,               0,            SYNTH_ROOT, 0},
    [SYNTH_VERSION] = {"version", 0444,                 SYNTH_ROOT,   SYNTH_VERSION, 0},
    [SYNTH_STATUS]  = {"status",  0444,                 SYNTH_ROOT,   SYNTH_STATUS, 0},
    [SYNTH_GPIO]    = {"gpio",    DIR_RX,               SYNTH_ROOT,   SYNTH_GPIO, 0},
    [SYNTH_LED]     = {"led",     0666,                 SYNTH_GPIO,   SYNTH_LED, E9P_NF_CMD},
    [SYNTH_BUTTON]  = {"button",  0444,                 SYNTH_GPIO,   SYNTH_BUTTON, 0},
    [SYNTH_SCRATCH] = {"scratch", 0666,                 SYNTH_ROOT,   SYNTH_SCRATCH, 0},
    [SYNTH_PATTERN] = {"pattern", 0444,                 SYNTH_ROOT,   SYNTH_PATTERN, 0},
    [SYNTH_SINK]    = {"sink",    0222,                 SYNTH_ROOT,   SYNTH_SINK, E9P_NF_CMD},
    [SYNTH_SECRET]  = {"secret",  0600,                 SYNTH_ROOT,   SYNTH_SECRET, 0},
    [SYNTH_PRIVATE] = {"private", E9P_DMDIR | 0700,     SYNTH_ROOT,   SYNTH_PRIVATE, 0},
    [SYNTH_INSIDE]  = {"inside",  0644,                 SYNTH_PRIVATE, SYNTH_INSIDE, 0},
};

static const char version_text[] = "embedded-9p synth 0\n";

static uint64_t mono_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u;
}

uint8_t synth_pattern_byte(uint64_t off)
{
    return (uint8_t)((off * 31u) ^ (off >> 8) ^ (off >> 16));
}

/* Copy the slice [off, off+count) of `src[0..len)` into buf. */
static int32_t slice(const uint8_t *src, size_t len, uint64_t off,
                     uint8_t *buf, uint32_t count)
{
    size_t n;
    if (off >= len)
        return 0;
    n = len - (size_t)off;
    if (n > count)
        n = count;
    memcpy(buf, src + off, n);
    return (int32_t)n;
}

/* Fixed-width fields keep the length constant, so a client that reads in two
 * steps (data, then end-of-file at offset == length) sees a consistent text.
 * Without per-open snapshots this is the only safe shape for live status. */
static size_t status_text(const synth *s, char *out, size_t cap)
{
    e9p_tcp_stats st;
    unsigned active = 0, waiting = 0, peak = 0;
    unsigned long long frames = 0, up = (mono_ms() - s->t0_ms) / 1000u;
    int n;
    if (s->srv) {
        e9p_tcp_stats_get(s->srv, &st);
        active = st.active;
        waiting = st.waiting;
        peak = st.peak_fids;
        frames = st.frames;
    }
    n = snprintf(out, cap, "up=%08llus conns=%02u wait=%02u fidpeak=%03u frames=%012llu\n",
                 up % 100000000ull, active % 100u, waiting % 100u,
                 peak % 1000u, frames % 1000000000000ull);
    return n > 0 ? (size_t)n : 0;
}

static int32_t p_read(void *ctx, const e9p_node *n, uint64_t off, uint8_t *buf,
                      uint32_t count)
{
    synth *s = ctx;
    s->reads++;
    switch (n->app_id) {
    case SYNTH_VERSION:
        return slice((const uint8_t *)version_text, sizeof version_text - 1,
                     off, buf, count);
    case SYNTH_STATUS: {
        char tmp[96];
        size_t len = status_text(s, tmp, sizeof tmp);
        return slice((const uint8_t *)tmp, len, off, buf, count);
    }
    case SYNTH_LED:
        return slice((const uint8_t *)(s->led ? "1\n" : "0\n"), 2, off, buf,
                     count);
    case SYNTH_BUTTON:
        return slice((const uint8_t *)(s->button ? "1\n" : "0\n"), 2, off, buf,
                     count);
    case SYNTH_SCRATCH:
        return slice(s->scratch, s->scratch_len, off, buf, count);
    case SYNTH_PATTERN: {
        uint32_t i, k;
        if (off >= SYNTH_PATTERN_LEN)
            return 0;
        k = SYNTH_PATTERN_LEN - (uint32_t)off;
        if (k > count)
            k = count;
        for (i = 0; i < k; i++)
            buf[i] = synth_pattern_byte(off + i);
        return (int32_t)k;
    }
    case SYNTH_INSIDE:
        return slice((const uint8_t *)"inside\n", 7, off, buf, count);
    default:
        return -E9P_E_NOSYS;
    }
}

static int32_t p_write(void *ctx, const e9p_node *n, uint64_t off,
                       const uint8_t *buf, uint32_t count)
{
    synth *s = ctx;
    s->writes++;
    switch (n->app_id) {
    case SYNTH_LED:
        /* "0" or "1", optionally followed by a newline. */
        if (count < 1 || count > 2 || (buf[0] != '0' && buf[0] != '1') ||
            (count == 2 && buf[1] != '\n'))
            return -E9P_E_INVAL;
        s->led = (buf[0] == '1');
        return (int32_t)count;
    case SYNTH_SCRATCH: {
        uint64_t end;
        if (count == 0) /* empty write: no data, so no change of content/length */
            return 0;
        if (off >= SYNTH_SCRATCH_MAX)
            return count ? -E9P_E_NOSPC : 0;
        if (off + count > SYNTH_SCRATCH_MAX)
            count = (uint32_t)(SYNTH_SCRATCH_MAX - off); /* short write */
        if (off > s->scratch_len)
            memset(s->scratch + s->scratch_len, 0,
                   (size_t)off - s->scratch_len);
        memcpy(s->scratch + off, buf, count);
        end = off + count;
        if (end > s->scratch_len)
            s->scratch_len = (uint32_t)end;
        return (int32_t)count;
    }
    case SYNTH_SINK:
        s->sink_bytes += count;
        return (int32_t)count;
    default:
        return -E9P_E_NOSYS;
    }
}

static int32_t p_open(void *ctx, const e9p_node *n, uint8_t mode)
{
    synth *s = ctx;
    (void)n;
    (void)mode; /* the core handles OTRUNC through p_truncate */
    s->opens++;
    return 0;
}

static void p_clunk(void *ctx, const e9p_node *n)
{
    synth *s = ctx;
    (void)n;
    s->clunks++;
}

/* Reported lengths. Rules (docs/semantics.md, "Resource kinds and length"):
 * finite content reports its exact size; instantaneous state reports its
 * FIXED width (led, button and status are formatted to constant widths), so
 * stat and read agree at every moment; nodes nobody can read report 0. */
static uint64_t p_length(void *ctx, const e9p_node *n)
{
    synth *s = ctx;
    switch (n->app_id) {
    case SYNTH_VERSION: return sizeof version_text - 1;
    case SYNTH_STATUS: {
        char tmp[96];
        return status_text(s, tmp, sizeof tmp);
    }
    case SYNTH_LED:
    case SYNTH_BUTTON: return 2;
    case SYNTH_SCRATCH: return s->scratch_len;
    case SYNTH_PATTERN: return SYNTH_PATTERN_LEN;
    case SYNTH_INSIDE: return 7;
    default: return 0;
    }
}

/* Single truncation hook (Topen|OTRUNC and Twstat length both land here).
 * Only scratch holds finite mutable content; led and sink are E9P_NF_CMD and
 * never reach this callback; every other node is read-only. */
static int32_t p_truncate(void *ctx, const e9p_node *n, uint64_t length)
{
    synth *s = ctx;
    if (n->app_id != SYNTH_SCRATCH)
        return -E9P_E_PERM;
    if (length > SYNTH_SCRATCH_MAX)
        return -E9P_E_NOSPC;
    if (length > s->scratch_len)
        memset(s->scratch + s->scratch_len, 0,
               (size_t)length - s->scratch_len);
    s->scratch_len = (uint32_t)length;
    return 0;
}

const e9p_provider synth_provider = {
    nodes, (uint16_t)(sizeof nodes / sizeof nodes[0]), "e9p",
    p_read, p_write, p_open, p_clunk, p_truncate, p_length,
};

void synth_init(synth *s)
{
    memset(s, 0, sizeof *s);
    s->t0_ms = mono_ms();
}
