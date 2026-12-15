#ifndef FAKE_RMT_ENCODER_H
#define FAKE_RMT_ENCODER_H
#include <stdint.h>
#include "esp_err.h"
typedef struct rmt_encoder_t rmt_encoder_t;
typedef rmt_encoder_t *rmt_encoder_handle_t;
typedef struct {
    unsigned int duration0 : 15;
    unsigned int level0 : 1;
    unsigned int duration1 : 15;
    unsigned int level1 : 1;
} rmt_symbol_word_t;
typedef struct {
    rmt_symbol_word_t bit0;
    rmt_symbol_word_t bit1;
    struct {
        uint32_t msb_first : 1;
    } flags;
} rmt_bytes_encoder_config_t;
esp_err_t rmt_new_bytes_encoder(const rmt_bytes_encoder_config_t *config,
                                rmt_encoder_handle_t *ret_encoder);
esp_err_t rmt_del_encoder(rmt_encoder_handle_t encoder);
#endif
