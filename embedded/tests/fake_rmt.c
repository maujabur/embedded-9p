/* SPDX-License-Identifier: MIT */
#include "fake_rmt.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "esp_log.h"
#include "esp_timer.h"

fake_rmt FR;

struct rmt_channel_t { int dummy; };
struct rmt_encoder_t { int dummy; };
static struct rmt_channel_t chan_obj;
static struct rmt_encoder_t enc_obj;
static rmt_tx_done_callback_t g_cb;
static void *g_cb_user;

void fake_rmt_reset(void)
{
    memset(&FR, 0, sizeof FR);
    FR.all_nonblocking = 1;
    g_cb = NULL;
    g_cb_user = NULL;
}

const char *esp_err_to_name(esp_err_t code)
{
    return code == ESP_OK ? "ESP_OK" : "ESP_ERR_x";
}

void fake_log(char level, const char *tag, const char *fmt, ...)
{
    va_list ap;
    (void)tag;
    if (level == 'E')
        FR.log_e++;
    else if (level == 'W')
        FR.log_w++;
    else
        FR.log_i++;
    va_start(ap, fmt);
    vsnprintf(FR.last_log, sizeof FR.last_log, fmt, ap);
    va_end(ap);
}

int64_t esp_timer_get_time(void)
{
    return FR.now_us;
}

esp_err_t rmt_new_tx_channel(const rmt_tx_channel_config_t *config,
                             rmt_channel_handle_t *ret_chan)
{
    FR.new_channel_calls++;
    FR.chan_cfg = *config;
    if (FR.fail_new_channel)
        return FR.fail_new_channel;
    FR.live_channels++;
    *ret_chan = &chan_obj;
    return ESP_OK;
}

esp_err_t rmt_del_channel(rmt_channel_handle_t channel)
{
    (void)channel;
    FR.del_channel_calls++;
    FR.live_channels--;
    return ESP_OK;
}

esp_err_t rmt_new_bytes_encoder(const rmt_bytes_encoder_config_t *config,
                                rmt_encoder_handle_t *ret_encoder)
{
    FR.new_encoder_calls++;
    FR.enc_cfg = *config;
    if (FR.fail_new_encoder)
        return FR.fail_new_encoder;
    FR.live_encoders++;
    *ret_encoder = &enc_obj;
    return ESP_OK;
}

esp_err_t rmt_del_encoder(rmt_encoder_handle_t encoder)
{
    (void)encoder;
    FR.del_encoder_calls++;
    FR.live_encoders--;
    return ESP_OK;
}

esp_err_t rmt_tx_register_event_callbacks(rmt_channel_handle_t tx_channel,
                                          const rmt_tx_event_callbacks_t *cbs,
                                          void *user_data)
{
    (void)tx_channel;
    FR.register_calls++;
    if (FR.fail_register)
        return FR.fail_register;
    g_cb = cbs->on_trans_done;
    g_cb_user = user_data;
    return ESP_OK;
}

esp_err_t rmt_enable(rmt_channel_handle_t channel)
{
    (void)channel;
    FR.enable_calls++;
    return FR.fail_enable ? FR.fail_enable : ESP_OK;
}

esp_err_t rmt_disable(rmt_channel_handle_t channel)
{
    (void)channel;
    FR.disable_calls++;
    return ESP_OK;
}

esp_err_t rmt_transmit(rmt_channel_handle_t tx_channel,
                       rmt_encoder_handle_t encoder, const void *payload,
                       size_t payload_bytes, const rmt_transmit_config_t *config)
{
    (void)tx_channel;
    (void)encoder;
    FR.transmit_calls++;
    FR.last_tx_cfg = *config;
    if (!config->flags.queue_nonblocking)
        FR.all_nonblocking = 0;
    if (FR.in_flight) {
        /* depth 1 and the only descriptor is busy */
        if (!config->flags.queue_nonblocking) {
            FR.would_block++; /* the real driver waits with portMAX_DELAY */
            return ESP_ERR_TIMEOUT;
        }
        return ESP_ERR_INVALID_STATE;
    }
    if (FR.fail_transmit)
        return FR.fail_transmit;
    FR.in_flight = 1;
    FR.payload = payload;
    FR.payload_len = payload_bytes < sizeof FR.payload_copy
                         ? payload_bytes : sizeof FR.payload_copy;
    memcpy(FR.payload_copy, payload, FR.payload_len);
    return ESP_OK;
}

esp_err_t rmt_tx_wait_all_done(rmt_channel_handle_t tx_channel, int timeout_ms)
{
    (void)tx_channel;
    (void)timeout_ms;
    FR.wait_all_done_calls++;
    if (FR.in_flight)
        FR.would_block++; /* waits up to timeout_ms on the task */
    return ESP_ERR_TIMEOUT;
}

void fake_rmt_touch(void)
{
    if (!FR.in_flight)
        return;
    if (memcmp(FR.payload, FR.payload_copy, FR.payload_len) != 0)
        FR.payload_changed++;
}

int fake_rmt_complete(void)
{
    rmt_tx_done_event_data_t ed;
    if (!FR.in_flight)
        return -1;
    fake_rmt_touch(); /* the encoder reads the buffer up to the end */
    if (FR.n_completed < 16)
        memcpy(FR.completed_frames[FR.n_completed], FR.payload, 3);
    FR.n_completed++;
    FR.in_flight = 0;
    ed.num_symbols = 25;
    if (g_cb)
        g_cb(&chan_obj, &ed, g_cb_user);
    return 0;
}
