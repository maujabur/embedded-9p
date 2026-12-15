/* SPDX-License-Identifier: MIT */
#include "e9p_led.h"

#include <string.h>

#include "board/e9p_ws2812.h"
#include "driver/rmt_encoder.h"
#include "driver/rmt_tx.h"
#include "esp_log.h"
#include "esp_timer.h"

#define TAG "e9p-led"

/* 10 MHz: one RMT tick is 0.1 us. WS2812B nominal bit times: a 0 is 0.4 us high
 * and 0.8 us low, a 1 is 0.8 us high and 0.4 us low (tolerance about +-0.15 us
 * in the datasheet revisions I know of). These nominal values are NOT checked
 * against the part on the board; the first physical run is the check. */
#define RES_HZ 10000000u
#define T_SHORT 4u
#define T_LONG 8u

#ifdef CONFIG_E9P_LED_ENABLE

static rmt_channel_handle_t g_chan;
static rmt_encoder_handle_t g_enc;
static int g_chan_gpio = -1;
static e9p_ws2812 g_ws;

static uint64_t now_ms(void *ctx)
{
    (void)ctx;
    return (uint64_t)esp_timer_get_time() / 1000u;
}

/* Create the channel and encoder on first use. Never before a request. */
static int chan_open(int gpio)
{
    rmt_tx_channel_config_t cc;
    rmt_bytes_encoder_config_t ec;
    memset(&cc, 0, sizeof cc);
    cc.gpio_num = (gpio_num_t)gpio;
    cc.clk_src = RMT_CLK_SRC_DEFAULT;
    cc.resolution_hz = RES_HZ;
    cc.mem_block_symbols = 48;   /* one block of the ESP32-S3: 24 bits fit */
    cc.trans_queue_depth = 1;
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
    if (rmt_new_bytes_encoder(&ec, &g_enc) != ESP_OK ||
        rmt_enable(g_chan) != ESP_OK) {
        if (g_enc) { rmt_del_encoder(g_enc); g_enc = NULL; }
        rmt_del_channel(g_chan);
        g_chan = NULL;
        return -1;
    }
    g_chan_gpio = gpio;
    return 0;
}

/* Returns 0 only when the transmission has COMPLETED. */
static int hw_transmit(void *ctx, int gpio, const uint8_t *bytes, size_t n)
{
    rmt_transmit_config_t tc;
    (void)ctx;
    if (!g_chan && chan_open(gpio) != 0) {
        ESP_LOGE(TAG, "RMT channel could not be created");
        return -1;
    }
    if (gpio != g_chan_gpio)
        return -1; /* the pin is fixed once the channel exists */
    memset(&tc, 0, sizeof tc);
    tc.loop_count = 0;
    tc.flags.eot_level = 0; /* line idles low: that is the WS2812 reset */
    if (rmt_transmit(g_chan, g_enc, bytes, n, &tc) != ESP_OK)
        return -1;
    if (rmt_tx_wait_all_done(g_chan, CONFIG_E9P_LED_TX_TIMEOUT_MS) != ESP_OK) {
        ESP_LOGE(TAG, "RMT transmission did not complete in %d ms",
                 CONFIG_E9P_LED_TX_TIMEOUT_MS);
        return -1;
    }
    return 0;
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
    hw.ctx = NULL;
    hw.transmit = hw_transmit;
    if (e9p_ws2812_init(&g_ws, &c, &hw, now_ms, NULL) != 0)
        return ESP_ERR_INVALID_ARG;
    if (!e9p_ws2812_pin_allowed(c.gpio))
        ESP_LOGE(TAG, "GPIO%d is not an allowed LED pin: every LED request "
                      "will be refused and the pin is not driven", c.gpio);
    else
        ESP_LOGI(TAG, "WS2812 on GPIO%d (reference, unverified on this unit), "
                      "cap %d, min interval %d ms; pin untouched until the "
                      "first request", c.gpio, CONFIG_E9P_LED_BRIGHTNESS_CAP,
                 CONFIG_E9P_LED_MIN_INTERVAL_MS);
    *out = e9p_ws2812_port(&g_ws);
    return ESP_OK;
}

#else /* !CONFIG_E9P_LED_ENABLE */

esp_err_t e9p_led_port(e9p_board_port *out)
{
    (void)out;
    return ESP_ERR_NOT_SUPPORTED;
}

#endif
