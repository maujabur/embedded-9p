/* SPDX-License-Identifier: MIT */
/*
 * e9p_led.h - onboard WS2812 LED port for the board provider, over the RMT
 * peripheral (M003-C). The policy (pin list, brightness cap, frame spacing,
 * colour order) is board/e9p_ws2812.c, tested on the host; this component only
 * supplies the transmission. Configuration: Kconfig "Embedded 9P onboard LED".
 */
#ifndef E9P_LED_H
#define E9P_LED_H

#include "board/e9p_board.h"
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Fill `out` with the board port for the onboard LED. Does NOT touch the pin or
 * the RMT peripheral: the channel is created at the first applied request.
 * Call once. Returns ESP_ERR_NOT_SUPPORTED if CONFIG_E9P_LED_ENABLE is off,
 * ESP_ERR_INVALID_ARG for a bad argument. A pin that the policy refuses is
 * logged here and every apply is refused later (counted in `ap_rej`). */
esp_err_t e9p_led_port(e9p_board_port *out);

#ifdef __cplusplus
}
#endif

#endif
