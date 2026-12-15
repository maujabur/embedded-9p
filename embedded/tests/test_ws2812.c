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

static struct { unsigned calls; int gpio; const uint8_t *ptr; uint8_t bytes[8];
                size_t n; int rc; uint32_t done; } hw;
static int fake_submit(void *ctx, int gpio, const uint8_t *b, size_t n)
{
    (void)ctx;
    hw.calls++;
    hw.gpio = gpio;
    hw.n = n;
    hw.ptr = b;
    memcpy(hw.bytes, b, n < sizeof hw.bytes ? n : sizeof hw.bytes);
    return hw.rc;
}
static uint32_t fake_done(void *ctx) { (void)ctx; return hw.done; }

static e9p_ws2812_cfg base(void)
{
    e9p_ws2812_cfg c;
    c.gpio = 21;
    c.order = E9P_WS_GRB;
    c.on_r = 255; c.on_g = 255; c.on_b = 255;
    c.cap = 16;
    c.min_interval_ms = 20;
    c.tx_timeout_ms = 20;
    return c;
}

static e9p_ws2812 w;
static unsigned events[8];
static void on_ev(void *ctx, e9p_ws_event ev, uint32_t d)
{
    (void)ctx; (void)d;
    events[ev]++;
}
static void setup(const e9p_ws2812_cfg *c)
{
    e9p_ws2812_hw h;
    h.ctx = NULL;
    h.submit = fake_submit;
    h.completions = fake_done;
    memset(&hw, 0, sizeof hw);
    memset(events, 0, sizeof events);
    g_now = 1000;
    CHECK(e9p_ws2812_init(&w, c, &h, clock_now, NULL) == 0);
    w.on_event = on_ev;
}

/* submit + complete one frame; returns the outcome */
static int cycle(int on)
{
    int r = e9p_ws2812_apply(&w, on);
    if (r != E9P_BOARD_APPLY_PENDING)
        return r;
    hw.done++;
    return e9p_ws2812_apply_poll(&w);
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
    CHECK(e9p_ws2812_apply(&w, 1) == E9P_BOARD_APPLY_PENDING);
    CHECK(hw.calls == 1 && hw.gpio == 21 && hw.n == 3);
    CHECK(hw.ptr == w.frame);                    /* the persistent buffer */
    CHECK(hw.bytes[0] == 16 && hw.bytes[1] == 16 && hw.bytes[2] == 16);
    CHECK(w.state == E9P_WS_PENDING);
    CHECK(e9p_ws2812_apply_poll(&w) == E9P_BOARD_APPLY_PENDING);
    CHECK(e9p_ws2812_apply(&w, 0) == E9P_BOARD_APPLY_RETRY); /* one at a time */
    CHECK(hw.calls == 1 && w.frame[0] == 16);    /* buffer untouched */
    hw.done = 1;
    CHECK(e9p_ws2812_apply_poll(&w) == E9P_BOARD_APPLY_OK);
    CHECK(w.state == E9P_WS_IDLE && w.frames_sent == 1);
    /* spacing from the observed completion */
    g_now += 19;
    CHECK(e9p_ws2812_apply(&w, 0) == E9P_BOARD_APPLY_RETRY && hw.calls == 1);
    g_now += 1;
    CHECK(cycle(0) == E9P_BOARD_APPLY_OK);
    CHECK(hw.calls == 2 && hw.bytes[0] == 0 && hw.bytes[1] == 0 && hw.bytes[2] == 0);
    CHECK(e9p_ws2812_output_state(&w) == E9P_BOARD_OUT_UP);

    /* a pin that is not allowed is refused BEFORE the output is touched */
    c.gpio = 19;
    setup(&c);
    CHECK(e9p_ws2812_apply(&w, 1) == E9P_BOARD_APPLY_REFUSED);
    CHECK(e9p_ws2812_apply(&w, 0) == E9P_BOARD_APPLY_REFUSED);
    CHECK(hw.calls == 0 && w.state == E9P_WS_IDLE);

    /* a cap of 0 refuses "on" (it cannot light) but off is allowed */
    c = base(); c.cap = 0;
    setup(&c);
    CHECK(e9p_ws2812_apply(&w, 1) == E9P_BOARD_APPLY_REFUSED && hw.calls == 0);
    CHECK(cycle(0) == E9P_BOARD_APPLY_OK && hw.calls == 1);

    /* the interval is measured from the observed END of the frame */
    c = base();
    setup(&c);
    CHECK(e9p_ws2812_apply(&w, 1) == E9P_BOARD_APPLY_PENDING);
    g_now += 15;                                /* completion seen 15 ms later */
    hw.done = 1;
    CHECK(e9p_ws2812_apply_poll(&w) == E9P_BOARD_APPLY_OK);
    g_now += 19;
    CHECK(e9p_ws2812_apply(&w, 0) == E9P_BOARD_APPLY_RETRY);
    g_now += 1;
    CHECK(e9p_ws2812_apply(&w, 0) == E9P_BOARD_APPLY_PENDING);

    /* a clock that stepped backwards must not wedge the output */
    c = base();
    setup(&c);
    CHECK(cycle(1) == E9P_BOARD_APPLY_OK);
    g_now -= 500;
    CHECK(cycle(0) == E9P_BOARD_APPLY_OK);
}

static void test_timeout_isolates_for_good(void)
{
    e9p_ws2812_cfg c = base();
    setup(&c);
    CHECK(e9p_ws2812_apply(&w, 1) == E9P_BOARD_APPLY_PENDING);
    g_now += 19;
    CHECK(e9p_ws2812_apply_poll(&w) == E9P_BOARD_APPLY_PENDING);
    g_now += 1;
    CHECK(e9p_ws2812_apply_poll(&w) == E9P_BOARD_APPLY_FAILED);
    CHECK(w.state == E9P_WS_ISOLATED && w.isolated_by == E9P_WS_EV_ISOLATED_TIMEOUT);
    CHECK(events[E9P_WS_EV_ISOLATED_TIMEOUT] == 1 && w.frames_failed == 1);
    CHECK(e9p_ws2812_output_state(&w) == E9P_BOARD_OUT_ISOLATED);
    /* OFF afterwards: refused, nothing submitted, buffer as it was */
    g_now += 1000;
    CHECK(e9p_ws2812_apply(&w, 0) == E9P_BOARD_APPLY_REFUSED);
    CHECK(hw.calls == 1 && w.frame[0] == 16 && w.frame[1] == 16 && w.frame[2] == 16);
    /* a late completion: counted once, nothing else changes */
    hw.done = 1;
    CHECK(e9p_ws2812_output_state(&w) == E9P_BOARD_OUT_ISOLATED);
    CHECK(e9p_ws2812_output_state(&w) == E9P_BOARD_OUT_ISOLATED);
    CHECK(w.late_completions == 1 && events[E9P_WS_EV_LATE_COMPLETION] == 1);
    CHECK(e9p_ws2812_apply(&w, 0) == E9P_BOARD_APPLY_REFUSED && hw.calls == 1);
    CHECK(e9p_ws2812_apply_poll(&w) == E9P_BOARD_APPLY_FAILED); /* nothing ours */
    /* a completion present when the board finally looks is accepted */
    setup(&c);
    CHECK(e9p_ws2812_apply(&w, 1) == E9P_BOARD_APPLY_PENDING);
    hw.done = 1;
    g_now += 250;                               /* the loop looked late */
    CHECK(e9p_ws2812_apply_poll(&w) == E9P_BOARD_APPLY_OK);
}

static void test_submit_failure_and_count_anomalies(void)
{
    e9p_ws2812_cfg c = base();
    setup(&c);
    hw.rc = -1;
    CHECK(e9p_ws2812_apply(&w, 1) == E9P_BOARD_APPLY_FAILED);
    CHECK(w.state == E9P_WS_ISOLATED && events[E9P_WS_EV_ISOLATED_SUBMIT] == 1);
    hw.rc = 0;
    g_now += 100;
    CHECK(e9p_ws2812_apply(&w, 0) == E9P_BOARD_APPLY_REFUSED && hw.calls == 1);
    /* completion count jumps by two while pending */
    setup(&c);
    CHECK(e9p_ws2812_apply(&w, 1) == E9P_BOARD_APPLY_PENDING);
    hw.done = 2;
    CHECK(e9p_ws2812_apply_poll(&w) == E9P_BOARD_APPLY_FAILED);
    CHECK(w.state == E9P_WS_ISOLATED && events[E9P_WS_EV_ISOLATED_COUNT] == 1);
    CHECK(e9p_ws2812_output_state(&w) == E9P_BOARD_OUT_ISOLATED);
    CHECK(w.late_completions == 0);             /* not mistaken for a late one */
    /* a spurious completion while idle is caught before the next submit */
    setup(&c);
    CHECK(cycle(1) == E9P_BOARD_APPLY_OK);
    hw.done++;
    g_now += 20;
    CHECK(e9p_ws2812_apply(&w, 0) == E9P_BOARD_APPLY_REFUSED);
    CHECK(hw.calls == 1 && w.state == E9P_WS_ISOLATED);
}

static void test_interval_floor(void)
{
    e9p_ws2812_cfg c = base();
    c.min_interval_ms = 0;                 /* asked for no spacing at all */
    c.tx_timeout_ms = 0;
    setup(&c);
    CHECK(w.cfg.min_interval_ms == 1 && w.cfg.tx_timeout_ms == 1);
    CHECK(cycle(1) == E9P_BOARD_APPLY_OK);
    CHECK(e9p_ws2812_apply(&w, 0) == E9P_BOARD_APPLY_RETRY); /* same millisecond */
    g_now += 1;
    CHECK(cycle(0) == E9P_BOARD_APPLY_OK);
}

static void test_init_validation(void)
{
    e9p_ws2812_cfg c = base();
    e9p_ws2812_hw h;
    e9p_ws2812 x;
    h.ctx = NULL; h.submit = fake_submit; h.completions = fake_done;
    CHECK(e9p_ws2812_init(&x, &c, &h, clock_now, NULL) == 0);
    CHECK(e9p_ws2812_init(NULL, &c, &h, clock_now, NULL) == -1);
    CHECK(e9p_ws2812_init(&x, NULL, &h, clock_now, NULL) == -1);
    CHECK(e9p_ws2812_init(&x, &c, NULL, clock_now, NULL) == -1);
    CHECK(e9p_ws2812_init(&x, &c, &h, NULL, NULL) == -1);
    h.submit = NULL;
    CHECK(e9p_ws2812_init(&x, &c, &h, clock_now, NULL) == -1);
    h.submit = fake_submit;
    h.completions = NULL;
    CHECK(e9p_ws2812_init(&x, &c, &h, clock_now, NULL) == -1);
    h.completions = fake_done;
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
    const e9p_provider *pv = &e9p_board_provider;
    uint8_t buf[4];
    int i;
    setup(&c);
    p = e9p_ws2812_port(&w);
    CHECK(p.confirm_led == NULL && p.observe_button == NULL);
    CHECK(p.apply_poll != NULL && p.output_state != NULL);
    info.fw_version = "t"; info.sdk_version = "t"; info.msize = 4096; info.max_fids = 8;
    CHECK(e9p_board_init(&b, &p, &info) == 0);
    CHECK(pv->write(&b, &pv->nodes[4], 0, (const uint8_t *)"1\n", 2) == 2);
    CHECK(hw.calls == 0);                     /* the callback sent nothing */
    e9p_board_poll(&b);
    CHECK(hw.calls == 1 && b.inflight == 1 && b.app_led == -1);
    hw.done = 1;
    e9p_board_poll(&b);
    CHECK(b.req_led == 1 && b.app_led == 1 && b.conf_led == -1 && b.inflight == 0);
    for (i = 0; i < 5; i++)
        e9p_board_poll(&b);
    CHECK(b.conf_led == -1);                  /* never confirmed */
    CHECK(pv->read(&b, &pv->nodes[4], 0, buf, 4) == 2 && buf[0] == '?');
    CHECK(pv->read(&b, &pv->nodes[6], 0, buf, 4) == 2 && buf[0] == '1');
    /* too soon: retried, in order */
    CHECK(pv->write(&b, &pv->nodes[4], 0, (const uint8_t *)"0", 1) == 1);
    e9p_board_poll(&b);
    CHECK(b.apply_pending == 1 && b.app_led == 1 && b.apply_retries == 1);
    g_now += 20;
    e9p_board_poll(&b);
    CHECK(b.inflight == 1 && hw.calls == 2);
    hw.done = 2;
    e9p_board_poll(&b);
    CHECK(b.app_led == 0);
    /* timeout: applied unknown, isolated, then every request refused */
    g_now += 20;
    CHECK(pv->write(&b, &pv->nodes[4], 0, (const uint8_t *)"1", 1) == 1);
    e9p_board_poll(&b);
    CHECK(b.inflight == 1);
    g_now += 20;
    e9p_board_poll(&b);
    CHECK(b.app_led == -1 && b.apply_refused == 1 && b.out_state == E9P_BOARD_OUT_ISOLATED);
    CHECK(pv->write(&b, &pv->nodes[4], 0, (const uint8_t *)"0", 1) == 1);
    e9p_board_poll(&b);
    CHECK(b.apply_refused == 2 && hw.calls == 3 && b.app_led == -1);
}

int main(void)
{
    test_pin_policy();
    test_frames_and_orders();
    test_apply_policy();
    test_timeout_isolates_for_good();
    test_submit_failure_and_count_anomalies();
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
