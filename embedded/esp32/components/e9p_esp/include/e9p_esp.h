/* SPDX-License-Identifier: MIT */
/*
 * e9p_esp.h - ESP-IDF adapter for the embedded 9P server (M003-A).
 *
 * Binds the socket-agnostic engine (embedded/net/e9p_net.h) to the lwIP
 * socket API and runs it on one static FreeRTOS task. Everything is bounded
 * at build time (Kconfig "Embedded 9P server"): one active connection, one
 * waiting, static session, fids and buffers, static task stack. No PSRAM.
 *
 * The caller must have a working IPv4 network interface before e9p_esp_start()
 * (the adapter does not touch Wi-Fi). The server listens on all interfaces,
 * with no authentication and no encryption: use it only on a trusted,
 * isolated network.
 */
#ifndef E9P_ESP_H
#define E9P_ESP_H

#include "esp_err.h"
#include "net/e9p_net.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct e9p_esp_config {
    const e9p_provider *provider;
    void *provider_ctx;
    /* Optional. Called on the server task once per loop iteration, after the
     * engine ran, never from inside a 9P callback. Must not block: it delays
     * every deadline. The logical board uses it for e9p_board_poll(). */
    void (*loop_hook)(void *ctx);
    void *hook_ctx;
} e9p_esp_config;

/* Create the listener and start the server task. Returns ESP_OK, or
 * ESP_ERR_INVALID_ARG, ESP_ERR_INVALID_STATE (already started or bad engine
 * configuration), ESP_FAIL (socket error; errno is logged). One server per
 * firmware. */
esp_err_t e9p_esp_start(const e9p_esp_config *cfg);

/* Snapshot of the engine counters, read without a lock. Call it from the
 * server task (loop_hook) for a consistent copy. From another task the
 * copy can be momentarily inconsistent, and a 64-bit counter can tear on a
 * 32-bit CPU: use it for logging, not for decisions. Returns
 * ESP_ERR_INVALID_STATE before e9p_esp_start(). */
esp_err_t e9p_esp_get_stats(e9p_net_stats *out);

#ifdef __cplusplus
}
#endif

#endif /* E9P_ESP_H */
