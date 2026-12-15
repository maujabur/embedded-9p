/* SPDX-License-Identifier: MIT */
/* WS2812 policy and frame logic, and its use through the board, against a
 * fake transmitter. No hardware, no RMT. */
#include <stdio.h>
#include <string.h>

#include "board/e9p_board.h"
#include "board/e9p_ws2812.h"

static int failures;
#define CHECK(c) do { if (!(c)) { failures++; \
    printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

static uint64_t g_now;
static uint64_t clock_now(void *u) { (void)u; return g_now; }

static struct { unsigned calls; int gpio; uint8_t bytes[8]; size_t n; int rc;
                uint64_t adv; } hw;
static int fake_tx(void *ctx, int gpio, const uint8_t *b, size_t n)
{
    (void)ctx;
    hw.calls++;
    hw.gpio = gpio;
    hw.n = n;
    memcpy(hw.bytes, b, n < sizeof hw.bytes ? n : sizeof hw.bytes);
    g_now += hw.adv;
    return hw.rc;
}

static e9p_ws2812_cfg base(void)
{
    e9p_ws2812_cfg c;
    c.gpio = 21;
    c.order = E9P_WS_GRB;
    c.on_r = 255; c.on_g = 255; c.on_b = 255;
    c.cap = 16;
    c.min_interval_ms = 20;
    return c;
}

static e9p_ws2812 w;
static void setup(const e9p_ws2812_cfg *c)
{
    e9p_ws2812_hw h;
    h.ctx = NULL;
    h.transmit = fake_tx;
    memset(&hw, 0, sizeof hw);
    g_now = 1000;
    CHECK(e9p_ws2812_init(&w, c, &h, clock_now, NULL) == 0);
}

static void test_pin_policy(void)
{
    static const int ok[] = {1, 2, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16,
                             17, 18, 21, 38, 39, 40, 41, 42, 47, 48};
    int g;
    unsigned i, n = 0;
    for (g = -3; g <= 52; g++) {
        int want = 0;
        for (i = 0; i < sizeof ok / sizeof ok[0]; i++)
            if (ok[i] == g)
                want = 1;
        CHECK(e9p_ws2812_pin_allowed(g) == want);
        n += (unsigned)want;
    }
    CHECK(n == sizeof ok / sizeof ok[0]);
    CHECK(e9p_ws2812_pin_allowed(21) == 1);        /* the reference pin */
    CHECK(e9p_ws2812_pin_allowed(19) == 0 && e9p_ws2812_pin_allowed(20) == 0);
    CHECK(e9p_ws2812_pin_allowed(0) == 0);          /* BOOT */
}

static void test_frames_and_orders(void)
{
    e9p_ws2812_cfg c = base();
    uint8_t f[3];
    static const struct { e9p_ws_order o; uint8_t b[3]; } exp[] = {
        /* on colour R=200 G=100 B=50 at cap 255 */
        {E9P_WS_GRB, {100, 200, 50}}, {E9P_WS_RGB, {200, 100, 50}},
        {E9P_WS_RBG, {200, 50, 100}}, {E9P_WS_GBR, {100, 50, 200}},
        {E9P_WS_BRG, {50, 200, 100}}, {E9P_WS_BGR, {50, 100, 200}},
    };
    unsigned i;
    c.cap = 255; c.on_r = 200; c.on_g = 100; c.on_b = 50;
    for (i = 0; i < sizeof exp / sizeof exp[0]; i++) {
        c.order = exp[i].o;
        e9p_ws2812_frame(&c, 1, f);
        CHECK(memcmp(f, exp[i].b, 3) == 0);
        e9p_ws2812_frame(&c, 0, f);
        CHECK(f[0] == 0 && f[1] == 0 && f[2] == 0);   /* off is all zero */
    }
    /* the cap scales every channel and is a ceiling */
    c = base();
    e9p_ws2812_frame(&c, 1, f);                       /* white at cap 16 */
    CHECK(f[0] == 16 && f[1] == 16 && f[2] == 16);
    c.on_r = 255; c.on_g = 128; c.on_b = 1;
    e9p_ws2812_frame(&c, 1, f);                       /* GRB: g, r, b */
    CHECK(f[0] == 8 && f[1] == 16 && f[2] == 0);
    for (i = 0; i < 256; i++) {
        unsigned cap;
        for (cap = 0; cap < 256; cap += 51) {
            c.cap = (uint8_t)cap; c.on_r = c.on_g = c.on_b = (uint8_t)i;
            e9p_ws2812_frame(&c, 1, f);
            CHECK(f[0] <= cap && f[1] <= cap && f[2] <= cap);
        }
    }
    c.cap = 255; c.on_r = c.on_g = c.on_b = 255;
    e9p_ws2812_frame(&c, 1, f);
    CHECK(f[0] == 255 && f[1] == 255 && f[2] == 255);
}

static void test_apply_policy(void)
{
    e9p_ws2812_cfg c = base();
    setup(&c);
    CHECK(e9p_ws2812_apply(&w, 1) == E9P_BOARD_APPLY_OK);
    CHECK(hw.calls == 1 && hw.gpio == 21 && hw.n == 3);
    CHECK(hw.bytes[0] == 16 && hw.bytes[1] == 16 && hw.bytes[2] == 16);
    /* too soon: retry, and nothing is sent */
    g_now += 19;
    CHECK(e9p_ws2812_apply(&w, 0) == E9P_BOARD_APPLY_RETRY);
    CHECK(hw.calls == 1);
    g_now += 1;                                       /* exactly the interval */
    CHECK(e9p_ws2812_apply(&w, 0) == E9P_BOARD_APPLY_OK);
    CHECK(hw.calls == 2 && hw.bytes[0] == 0 && hw.bytes[1] == 0 && hw.bytes[2] == 0);
    CHECK(w.frames_sent == 2);

    /* a pin that is not allowed is refused BEFORE the output is touched */
    c.gpio = 19;
    setup(&c);
    CHECK(e9p_ws2812_apply(&w, 1) == E9P_BOARD_APPLY_REFUSED);
    CHECK(e9p_ws2812_apply(&w, 0) == E9P_BOARD_APPLY_REFUSED);
    CHECK(hw.calls == 0);

    /* a cap of 0 refuses "on" (it cannot light) but off is allowed */
    c = base(); c.cap = 0;
    setup(&c);
    CHECK(e9p_ws2812_apply(&w, 1) == E9P_BOARD_APPLY_REFUSED && hw.calls == 0);
    CHECK(e9p_ws2812_apply(&w, 0) == E9P_BOARD_APPLY_OK && hw.calls == 1);

    /* a failed transmission: FAILED, and it does not start the interval */
    c = base();
    setup(&c);
    hw.rc = -1;
    CHECK(e9p_ws2812_apply(&w, 1) == E9P_BOARD_APPLY_FAILED);
    CHECK(w.frames_failed == 1 && w.frames_sent == 0);
    hw.rc = 0;
    CHECK(e9p_ws2812_apply(&w, 1) == E9P_BOARD_APPLY_OK);   /* no wait needed */
    CHECK(hw.calls == 2);

    /* the interval is measured from the END of the frame */
    c = base();
    setup(&c);
    hw.adv = 15;                                      /* the frame takes 15 ms */
    CHECK(e9p_ws2812_apply(&w, 1) == E9P_BOARD_APPLY_OK);
    hw.adv = 0;
    g_now += 19;                                      /* 34 ms since the start */
    CHECK(e9p_ws2812_apply(&w, 0) == E9P_BOARD_APPLY_RETRY);
    g_now += 1;
    CHECK(e9p_ws2812_apply(&w, 0) == E9P_BOARD_APPLY_OK);

    /* a clock that stepped backwards must not wedge the output */
    c = base();
    setup(&c);
    CHECK(e9p_ws2812_apply(&w, 1) == E9P_BOARD_APPLY_OK);
    g_now -= 500;
    CHECK(e9p_ws2812_apply(&w, 0) == E9P_BOARD_APPLY_OK);
}

static void test_interval_floor(void)
{
    e9p_ws2812_cfg c = base();
    c.min_interval_ms = 0;                 /* asked for no spacing at all */
    setup(&c);
    CHECK(w.cfg.min_interval_ms == 1);
    CHECK(e9p_ws2812_apply(&w, 1) == E9P_BOARD_APPLY_OK);
    CHECK(e9p_ws2812_apply(&w, 0) == E9P_BOARD_APPLY_RETRY); /* same millisecond */
    g_now += 1;
    CHECK(e9p_ws2812_apply(&w, 0) == E9P_BOARD_APPLY_OK);
}

static void test_init_validation(void)
{
    e9p_ws2812_cfg c = base();
    e9p_ws2812_hw h;
    e9p_ws2812 x;
    h.ctx = NULL; h.transmit = fake_tx;
    CHECK(e9p_ws2812_init(&x, &c, &h, clock_now, NULL) == 0);
    CHECK(e9p_ws2812_init(NULL, &c, &h, clock_now, NULL) == -1);
    CHECK(e9p_ws2812_init(&x, NULL, &h, clock_now, NULL) == -1);
    CHECK(e9p_ws2812_init(&x, &c, NULL, clock_now, NULL) == -1);
    CHECK(e9p_ws2812_init(&x, &c, &h, NULL, NULL) == -1);
    h.transmit = NULL;
    CHECK(e9p_ws2812_init(&x, &c, &h, clock_now, NULL) == -1);
    h.transmit = fake_tx;
    c.order = (e9p_ws_order)6;
    CHECK(e9p_ws2812_init(&x, &c, &h, clock_now, NULL) == -1);
}

/* Through the board: the port has no confirmation path, so a completed
 * transmission can never turn `led` into anything but '?'. */
static void test_through_the_board(void)
{
    e9p_ws2812_cfg c = base();
    e9p_board b;
    e9p_board_port p;
    e9p_board_info info;
    int i;
    setup(&c);
    p = e9p_ws2812_port(&w);
    CHECK(p.confirm_led == NULL && p.observe_button == NULL);
    info.fw_version = "t"; info.sdk_version = "t"; info.msize = 4096; info.max_fids = 8;
    CHECK(e9p_board_init(&b, &p, &info) == 0);
    {
        const e9p_provider *pv = &e9p_board_provider;
        uint8_t buf[4];
        /* write through the provider callback, as the session would */
        CHECK(pv->write(&b, &pv->nodes[4], 0, (const uint8_t *)"1\n", 2) == 2);
        CHECK(hw.calls == 0);                     /* the callback sent nothing */
        e9p_board_poll(&b);
        CHECK(hw.calls == 1);
        CHECK(b.req_led == 1 && b.app_led == 1 && b.conf_led == -1);
        for (i = 0; i < 5; i++)
            e9p_board_poll(&b);
        CHECK(b.conf_led == -1);                  /* never confirmed */
        CHECK(pv->read(&b, &pv->nodes[4], 0, buf, 4) == 2 && buf[0] == '?');
        CHECK(pv->read(&b, &pv->nodes[6], 0, buf, 4) == 2 && buf[0] == '1');
        /* two quick writes: the second waits for the interval, in order */
        CHECK(pv->write(&b, &pv->nodes[4], 0, (const uint8_t *)"0", 1) == 1);
        e9p_board_poll(&b);                       /* too soon: retried */
        CHECK(b.apply_pending == 1 && b.app_led == 1 && b.apply_retries == 1);
        g_now += 20;
        e9p_board_poll(&b);
        CHECK(b.apply_pending == 0 && b.app_led == 0 && hw.calls == 2);
        /* failed transmission: applied becomes unknown */
        g_now += 20;
        hw.rc = -1;
        CHECK(pv->write(&b, &pv->nodes[4], 0, (const uint8_t *)"1", 1) == 1);
        e9p_board_poll(&b);
        CHECK(b.app_led == -1 && b.apply_refused == 1);
    }
}

int main(void)
{
    test_pin_policy();
    test_frames_and_orders();
    test_apply_policy();
    test_interval_floor();
    test_init_validation();
    test_through_the_board();
    if (failures) {
        printf("test_ws2812: %d FAILED\n", failures);
        return 1;
    }
    printf("test_ws2812: all passed\n");
    return 0;
}
