/* SPDX-License-Identifier: MIT */
/* Scriptable fake of the ESP-IDF RMT TX driver, timer and log, for the host
 * test of the real adapter (esp32/components/e9p_led/e9p_led.c). It models
 * the parts of rmt_tx.c (5.5.6/6.0.2) that matter here: one transaction
 * descriptor (trans_queue_depth 1), rmt_transmit() blocking forever when no
 * descriptor is free and queue_nonblocking is 0, ESP_ERR_INVALID_STATE when
 * it is 1, completion by interrupt callback, and the payload read by the
 * driver until the transmission ends. */
#ifndef FAKE_RMT_H
#define FAKE_RMT_H

#include <stddef.h>
#include <stdint.h>

#include "driver/rmt_tx.h"

typedef struct fake_rmt {
    /* failure injection (ESP_OK = no failure) */
    int fail_new_channel, fail_new_encoder, fail_register, fail_enable;
    int fail_transmit;
    /* observations */
    unsigned new_channel_calls, new_encoder_calls, enable_calls;
    unsigned del_channel_calls, del_encoder_calls, disable_calls;
    unsigned transmit_calls, wait_all_done_calls, register_calls;
    unsigned would_block;       /* a call that would have waited forever */
    unsigned live_channels, live_encoders;
    rmt_tx_channel_config_t chan_cfg;
    rmt_bytes_encoder_config_t enc_cfg;
    rmt_transmit_config_t last_tx_cfg;
    unsigned all_nonblocking;   /* 1 while every transmit had queue_nonblocking */
    /* the transaction in flight: what the driver holds */
    int in_flight;
    const uint8_t *payload;     /* pointer the driver keeps */
    uint8_t payload_copy[8];    /* bytes as they were at submission */
    size_t payload_len;
    unsigned payload_changed;   /* times the held buffer differed from the copy */
    uint8_t completed_frames[16][3];
    unsigned n_completed;
    int64_t now_us;
    unsigned log_e, log_w, log_i;
    char last_log[256];
} fake_rmt;

extern fake_rmt FR;

void fake_rmt_reset(void);
/* The "hardware" finishes the transaction in flight: reads the payload (as the
 * encoder would; a dangling pointer is caught by ASan), calls the registered
 * interrupt callback. Returns 0, or -1 if nothing was in flight. */
int fake_rmt_complete(void);
/* Read the held payload as the encoder would while the transaction runs. */
void fake_rmt_touch(void);

#endif
