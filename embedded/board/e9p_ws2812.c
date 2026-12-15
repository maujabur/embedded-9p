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
    if (!w || !cfg || !hw || !hw->transmit || !now_ms ||
        (unsigned)cfg->order >= N_ORDERS)
        return -1;
    memset(w, 0, sizeof *w);
    w->cfg = *cfg;
    /* The low time between frames must exceed the longest WS2812 reset (some
     * datasheet revisions say 280 us): never allow less than 1 ms. */
    if (w->cfg.min_interval_ms < 1)
        w->cfg.min_interval_ms = 1;
    w->hw = *hw;
    w->now_ms = now_ms;
    w->now_ctx = now_ctx;
    return 0;
}

int e9p_ws2812_apply(void *ctx, int on)
{
    e9p_ws2812 *w = ctx;
    uint8_t frame[3];
    uint64_t now;
    /* Interlocks first, before the output is touched. */
    if (!e9p_ws2812_pin_allowed(w->cfg.gpio))
        return E9P_BOARD_APPLY_REFUSED;
    if (w->cfg.cap == 0 && on)
        return E9P_BOARD_APPLY_REFUSED; /* a lit command that cannot light */
    now = w->now_ms(w->now_ctx);
    if (w->have_last && now >= w->last_ms &&
        now - w->last_ms < w->cfg.min_interval_ms)
        return E9P_BOARD_APPLY_RETRY;
    e9p_ws2812_frame(&w->cfg, on, frame);
    if (w->hw.transmit(w->hw.ctx, w->cfg.gpio, frame, sizeof frame) != 0) {
        w->frames_failed++;
        return E9P_BOARD_APPLY_FAILED;
    }
    w->frames_sent++;
    w->have_last = 1;
    w->last_ms = w->now_ms(w->now_ctx); /* dated when the frame completed */
    return E9P_BOARD_APPLY_OK;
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
    p.confirm_led = NULL;     /* a WS2812 has no read-back: unknown, always */
    p.observe_button = NULL;  /* no verified input pin in this stage        */
    p.now_ms = port_now;
    return p;
}
