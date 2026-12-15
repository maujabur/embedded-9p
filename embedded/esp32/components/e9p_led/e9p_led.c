/* SPDX-License-Identifier: MIT */
/*
 * Onboard WS2812 over RMT: the transmission only (M003-C, corrected in M003-D).
 * Policy, buffer ownership, timeout and isolation are in board/e9p_ws2812.c.
 *
 * What this file guarantees towards the RMT driver:
 *  - the payload passed to rmt_transmit() is the frame inside the static
 *    e9p_ws2812 object (internal RAM, never on a stack); e9p_ws2812 never
 *    writes it while a transmission is pending or uncertain;
 *  - every rmt_transmit() uses queue_nonblocking = 1 on a channel with
 *    trans_queue_depth = 1, and e9p_ws2812 never submits while one is in
 *    flight, so the call cannot wait for a descriptor (ESP-IDF 5.5.6 and 6.0.2
 *    rmt_tx.c: with queue_nonblocking the COMPLETE queue is read with a timeout
 *    of 0);
 *  - rmt_tx_wait_all_done() is never called: completion is counted by the
 *    on_trans_done interrupt callback and polled;
 *  - after a timeout or any error the channel is left alone (not disabled,
 *    not deleted, not reused): the driver may still own the descriptor and the
 *    buffer. Isolation lasts until reboot.
 *
 * Host tests compile this exact file against fake ESP-IDF headers
 * (embedded/tests/fake_idf) with E9P_LED_TEST_HOOKS; see test_led_adapter.c.
 */
#include "e9p_led.h"

#include <string.h>

#include "board/e9p_ws2812.h"
#include "driver/rmt_encoder.h"
#include "driver/rmt_tx.h"
#include "esp_attr.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "sdkconfig.h"

#define TAG "e9p-led"

/* 10 MHz: one RMT tick is 0.1 us. WS2812B nominal bit times: a 0 is 0.4 us high
 * and 0.8 us low, a 1 is 0.8 us high and 0.4 us low. Not checked against the
 * part on the board; the first physical run is the check. */
#define RES_HZ 10000000u
#define T_SHORT 4u
#define T_LONG 8u

#ifdef CONFIG_E9P_LED_ENABLE

static rmt_channel_handle_t g_chan;
static rmt_encoder_handle_t g_enc;
static int g_chan_gpio = -1;
static e9p_ws2812 g_ws;
/* Completed transmissions. Written only by the interrupt callback, read by the
 * server task; an aligned 32-bit word, single writer. */
static volatile uint32_t g_done;

static uint64_t now_ms(void *ctx)
{
    (void)ctx;
    return (uint64_t)esp_timer_get_time() / 1000u;
}

/* Interrupt context: count, nothing else. No logging, no blocking. */
static bool IRAM_ATTR on_done(rmt_channel_handle_t ch,
                              const rmt_tx_done_event_data_t *ed, void *user)
{
    (void)ch;
    (void)ed;
    (void)user;
    g_done = g_done + 1u;
    return false; /* no higher-priority task woken */
}

/* Create the channel and encoder on first use. Never before a request. On any
 * failure everything acquired is released (nothing was submitted yet). */
static int chan_open(int gpio)
{
    rmt_tx_channel_config_t cc;
    rmt_bytes_encoder_config_t ec;
    rmt_tx_event_callbacks_t cbs;
    memset(&cc, 0, sizeof cc);
    cc.gpio_num = (gpio_num_t)gpio;
    cc.clk_src = RMT_CLK_SRC_DEFAULT;
    cc.resolution_hz = RES_HZ;
    cc.mem_block_symbols = 48;   /* one block of the ESP32-S3: 24 bits fit */
    cc.trans_queue_depth = 1;    /* one transaction, ever, at a time       */
    if (rmt_new_tx_channel(&cc, &g_chan) != ESP_OK) {
        g_chan = NULL;
        return -1;
    }
    memset(&ec, 0, sizeof ec);
    ec.bit0.level0 = 1; ec.bit0.duration0 = T_SHORT;
    ec.bit0.level1 = 0; ec.bit0.duration1 = T_LONG;
    ec.bit1.level0 = 1; ec.bit1.duration0 = T_LONG;
    ec.bit1.level1 = 0; ec.bit1.duration1 = T_SHORT;
    ec.flags.msb_first = 1;
    memset(&cbs, 0, sizeof cbs);
    cbs.on_trans_done = on_done;
    if (rmt_new_bytes_encoder(&ec, &g_enc) != ESP_OK) {
        g_enc = NULL;
        rmt_del_channel(g_chan);
        g_chan = NULL;
        return -1;
    }
    if (rmt_tx_register_event_callbacks(g_chan, &cbs, NULL) != ESP_OK ||
        rmt_enable(g_chan) != ESP_OK) {
        rmt_del_encoder(g_enc);
        g_enc = NULL;
        rmt_del_channel(g_chan);
        g_chan = NULL;
        return -1;
    }
    g_chan_gpio = gpio;
    return 0;
}

/* Non-blocking submission. 0 = queued. Any other outcome is reported as a
 * failure; e9p_ws2812 then isolates the output for good. */
static int hw_submit(void *ctx, int gpio, const uint8_t *bytes, size_t n)
{
    rmt_transmit_config_t tc;
    esp_err_t e;
    (void)ctx;
    /* Creation is attempted once: a failure makes e9p_ws2812 isolate the
     * output, so this is never called again (tested in test_led_adapter). */
    if (!g_chan && chan_open(gpio) != 0) {
        ESP_LOGE(TAG, "RMT channel could not be created");
        return -1;
    }
    if (gpio != g_chan_gpio)
        return -1; /* the pin is fixed once the channel exists */
    memset(&tc, 0, sizeof tc);
    tc.loop_count = 0;
    tc.flags.eot_level = 0;         /* line idles low: the WS2812 reset */
    tc.flags.queue_nonblocking = 1; /* never wait inside rmt_transmit   */
    e = rmt_transmit(g_chan, g_enc, bytes, n, &tc);
    if (e != ESP_OK) {
        ESP_LOGE(TAG, "rmt_transmit failed: %s", esp_err_to_name(e));
        return -1;
    }
    return 0;
}

static uint32_t hw_completions(void *ctx)
{
    (void)ctx;
    return g_done;
}

/* Runs on the server task (from e9p_board_poll), never in the interrupt. */
static void on_event(void *ctx, e9p_ws_event ev, uint32_t detail)
{
    (void)ctx;
    switch (ev) {
    case E9P_WS_EV_ISOLATED_TIMEOUT:
        ESP_LOGE(TAG, "LED output ISOLATED until reboot: no RMT completion %u ms "
                      "after submission; no further frame will be sent",
                 (unsigned)detail);
        break;
    case E9P_WS_EV_ISOLATED_SUBMIT:
        ESP_LOGE(TAG, "LED output ISOLATED until reboot: RMT submission or "
                      "channel creation failed");
        break;
    case E9P_WS_EV_ISOLATED_COUNT:
        ESP_LOGE(TAG, "LED output ISOLATED until reboot: RMT completion count "
                      "out of step (%u)", (unsigned)detail);
        break;
    case E9P_WS_EV_LATE_COMPLETION:
        ESP_LOGW(TAG, "late RMT completion after isolation (count %u); "
                      "ignored, the output stays isolated", (unsigned)detail);
        break;
    }
}

#if defined(CONFIG_E9P_LED_ORDER_RGB)
#define ORDER E9P_WS_RGB
#elif defined(CONFIG_E9P_LED_ORDER_RBG)
#define ORDER E9P_WS_RBG
#elif defined(CONFIG_E9P_LED_ORDER_GBR)
#define ORDER E9P_WS_GBR
#elif defined(CONFIG_E9P_LED_ORDER_BRG)
#define ORDER E9P_WS_BRG
#elif defined(CONFIG_E9P_LED_ORDER_BGR)
#define ORDER E9P_WS_BGR
#else
#define ORDER E9P_WS_GRB
#endif

esp_err_t e9p_led_port(e9p_board_port *out)
{
    e9p_ws2812_cfg c;
    e9p_ws2812_hw hw;
    if (!out)
        return ESP_ERR_INVALID_ARG;
    memset(&c, 0, sizeof c);
    c.gpio = CONFIG_E9P_LED_GPIO;
    c.order = ORDER;
    c.on_r = CONFIG_E9P_LED_ON_R;
    c.on_g = CONFIG_E9P_LED_ON_G;
    c.on_b = CONFIG_E9P_LED_ON_B;
    c.cap = CONFIG_E9P_LED_BRIGHTNESS_CAP;
    c.min_interval_ms = CONFIG_E9P_LED_MIN_INTERVAL_MS;
    c.tx_timeout_ms = CONFIG_E9P_LED_TX_TIMEOUT_MS;
    hw.ctx = NULL;
    hw.submit = hw_submit;
    hw.completions = hw_completions;
    if (e9p_ws2812_init(&g_ws, &c, &hw, now_ms, NULL) != 0)
        return ESP_ERR_INVALID_ARG;
    g_ws.on_event = on_event;
    if (!e9p_ws2812_pin_allowed(c.gpio))
        ESP_LOGE(TAG, "GPIO%d is not an allowed LED pin: every LED request "
                      "will be refused and the pin is not driven", c.gpio);
    else
        ESP_LOGI(TAG, "WS2812 on GPIO%d (reference, unverified on this unit), "
                      "cap %d, min interval %d ms, timeout %d ms; pin untouched "
                      "until the first request", c.gpio,
                 CONFIG_E9P_LED_BRIGHTNESS_CAP, CONFIG_E9P_LED_MIN_INTERVAL_MS,
                 CONFIG_E9P_LED_TX_TIMEOUT_MS);
    *out = e9p_ws2812_port(&g_ws);
    return ESP_OK;
}

#ifdef E9P_LED_TEST_HOOKS
/* Host tests only: start from a clean slate and look inside. */
void e9p_led_test_reset(void)
{
    g_chan = NULL;
    g_enc = NULL;
    g_chan_gpio = -1;
    g_done = 0;
    memset(&g_ws, 0, sizeof g_ws);
}
const uint8_t *e9p_led_test_frame(void) { return g_ws.frame; }
const e9p_ws2812 *e9p_led_test_ws(void) { return &g_ws; }
#endif

#else /* !CONFIG_E9P_LED_ENABLE */

esp_err_t e9p_led_port(e9p_board_port *out)
{
    (void)out;
    return ESP_ERR_NOT_SUPPORTED;
}

#endif
