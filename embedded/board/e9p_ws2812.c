/* SPDX-License-Identifier: MIT */
#include "board/e9p_ws2812.h"

#include <string.h>

int e9p_ws2812_pin_allowed(int gpio)
{
    if (gpio < 0 || gpio > 48)
        return 0;
    switch (gpio) {
    case 0:                                  /* BOOT, strapping            */
    case 3: case 45: case 46:                /* strapping                  */
    case 19: case 20:                        /* USB D-/D+: console, flash  */
    case 22: case 23: case 24: case 25:      /* do not exist on the ESP32-S3 */
    case 26: case 27: case 28: case 29:
    case 30: case 31: case 32:               /* in-package flash and PSRAM */
    case 33: case 34: case 35: case 36: case 37: /* reserved (PSRAM)       */
    case 43: case 44:                        /* UART0                      */
        return 0;
    default:
        return 1;
    }
}

/* Position (0 = R, 1 = G, 2 = B) of each wire byte, per order. */
static const uint8_t order_map[][3] = {
    [E9P_WS_GRB] = {1, 0, 2},
    [E9P_WS_RGB] = {0, 1, 2},
    [E9P_WS_RBG] = {0, 2, 1},
    [E9P_WS_GBR] = {1, 2, 0},
    [E9P_WS_BRG] = {2, 0, 1},
    [E9P_WS_BGR] = {2, 1, 0},
};
#define N_ORDERS (sizeof order_map / sizeof order_map[0])

static uint8_t scale(uint8_t v, uint8_t cap)
{
    /* v * cap / 255, rounded to nearest, never above cap */
    return (uint8_t)(((unsigned)v * cap + 127u) / 255u);
}

void e9p_ws2812_frame(const e9p_ws2812_cfg *cfg, int on, uint8_t out[3])
{
    uint8_t c[3];
    unsigned i;
    c[0] = on ? scale(cfg->on_r, cfg->cap) : 0;
    c[1] = on ? scale(cfg->on_g, cfg->cap) : 0;
    c[2] = on ? scale(cfg->on_b, cfg->cap) : 0;
    for (i = 0; i < 3; i++)
        out[i] = c[order_map[cfg->order][i]];
}

int e9p_ws2812_init(e9p_ws2812 *w, const e9p_ws2812_cfg *cfg,
                    const e9p_ws2812_hw *hw, uint64_t (*now_ms)(void *ctx),
                    void *now_ctx)
{
    if (!w || !cfg || !hw || !hw->submit || !hw->completions || !now_ms ||
        (unsigned)cfg->order >= N_ORDERS)
        return -1;
    memset(w, 0, sizeof *w);
    w->cfg = *cfg;
    /* The low time between frames must exceed the longest WS2812 reset (some
     * datasheet revisions say 280 us): never allow less than 1 ms. */
    if (w->cfg.min_interval_ms < 1)
        w->cfg.min_interval_ms = 1;
    if (w->cfg.tx_timeout_ms < 1)
        w->cfg.tx_timeout_ms = 1;
    w->hw = *hw;
    w->now_ms = now_ms;
    w->now_ctx = now_ctx;
    w->state = E9P_WS_IDLE;
    return 0;
}

static uint64_t now(const e9p_ws2812 *w)
{
    return w->now_ms(w->now_ctx);
}

static void isolate(e9p_ws2812 *w, e9p_ws_event why, uint32_t detail)
{
    w->state = E9P_WS_ISOLATED;
    w->isolated_by = why;
    w->frames_failed++;
    if (w->on_event)
        w->on_event(w->event_ctx, why, detail);
}

int e9p_ws2812_apply(void *ctx, int on)
{
    e9p_ws2812 *w = ctx;
    uint64_t t;
    /* Interlocks first, before the output is touched. */
    if (w->state == E9P_WS_ISOLATED)
        return E9P_BOARD_APPLY_REFUSED;
    if (w->state == E9P_WS_PENDING)
        return E9P_BOARD_APPLY_RETRY; /* the board never asks; defensive */
    if (!e9p_ws2812_pin_allowed(w->cfg.gpio))
        return E9P_BOARD_APPLY_REFUSED;
    if (w->cfg.cap == 0 && on)
        return E9P_BOARD_APPLY_REFUSED; /* a lit command that cannot light */
    t = now(w);
    if (w->have_last && t >= w->last_ms &&
        t - w->last_ms < w->cfg.min_interval_ms)
        return E9P_BOARD_APPLY_RETRY;
    /* The buffer is written only here, with nothing in flight. */
    e9p_ws2812_frame(&w->cfg, on, w->frame);
    w->seen = w->hw.completions(w->hw.ctx);
    if (w->seen != w->submitted) {
        isolate(w, E9P_WS_EV_ISOLATED_COUNT, w->seen);
        return E9P_BOARD_APPLY_REFUSED; /* nothing was sent */
    }
    if (w->hw.submit(w->hw.ctx, w->cfg.gpio, w->frame, sizeof w->frame) != 0) {
        /* Not submitted, or unknown: the hardware may still hold the buffer.
         * Isolate; never write the buffer or submit again. */
        isolate(w, E9P_WS_EV_ISOLATED_SUBMIT, 0);
        return E9P_BOARD_APPLY_FAILED;
    }
    w->submitted++;
    w->t_submit = now(w);
    w->state = E9P_WS_PENDING;
    return E9P_BOARD_APPLY_PENDING;
}

int e9p_ws2812_apply_poll(void *ctx)
{
    e9p_ws2812 *w = ctx;
    uint32_t c;
    uint64_t t;
    if (w->state != E9P_WS_PENDING)
        return E9P_BOARD_APPLY_FAILED; /* nothing of ours in flight */
    c = w->hw.completions(w->hw.ctx);
    if (c == w->submitted) {           /* exactly transmission #submitted */
        w->seen = c;
        w->state = E9P_WS_IDLE;
        w->frames_sent++;
        w->have_last = 1;
        w->last_ms = now(w);           /* spacing from the observed end */
        return E9P_BOARD_APPLY_OK;
    }
    if (c != w->submitted - 1u) {      /* moved by more than one, or back */
        isolate(w, E9P_WS_EV_ISOLATED_COUNT, c);
        w->seen = c;
        return E9P_BOARD_APPLY_FAILED;
    }
    t = now(w);
    if (t >= w->t_submit && t - w->t_submit >= w->cfg.tx_timeout_ms) {
        isolate(w, E9P_WS_EV_ISOLATED_TIMEOUT, (uint32_t)(t - w->t_submit));
        return E9P_BOARD_APPLY_FAILED;
    }
    return E9P_BOARD_APPLY_PENDING;
}

int e9p_ws2812_output_state(void *ctx)
{
    e9p_ws2812 *w = ctx;
    if (w->state == E9P_WS_ISOLATED) {
        uint32_t c = w->hw.completions(w->hw.ctx);
        if (c != w->seen) {            /* a completion after we gave up */
            w->late_completions += c - w->seen;
            w->seen = c;
            if (w->on_event)
                w->on_event(w->event_ctx, E9P_WS_EV_LATE_COMPLETION, c);
        }
        return E9P_BOARD_OUT_ISOLATED;
    }
    return E9P_BOARD_OUT_UP;
}

static uint64_t port_now(void *ctx)
{
    e9p_ws2812 *w = ctx;
    return w->now_ms(w->now_ctx);
}

e9p_board_port e9p_ws2812_port(e9p_ws2812 *w)
{
    e9p_board_port p;
    memset(&p, 0, sizeof p);
    p.ctx = w;
    p.apply_led = e9p_ws2812_apply;
    p.apply_poll = e9p_ws2812_apply_poll;
    p.output_state = e9p_ws2812_output_state;
    p.confirm_led = NULL;     /* a WS2812 has no read-back: unknown, always */
    p.observe_button = NULL;  /* no verified input pin in this stage        */
    p.now_ms = port_now;
    return p;
}
