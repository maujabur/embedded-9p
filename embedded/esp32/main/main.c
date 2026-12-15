/* SPDX-License-Identifier: MIT */
/*
 * First embedded 9P image (M003-A): Wi-Fi station + the logical board
 * provider served over plain 9P2000/TCP.
 *
 * - Logical LED and button. The LED is the onboard WS2812 driven through RMT
 *   (components/e9p_led; pin, order, colour and brightness cap are Kconfig),
 *   only when CONFIG_E9P_LED_ENABLE is set and only at the first request. The
 *   pin is the Waveshare reference, unverified on this unit. A completed
 *   transmission is "applied"; the LED has no read-back, so `led` stays '?'.
 *   With the LED disabled, the board port is the simulation. No input pin is
 *   read: the button is unknown ('?').
 * - Wi-Fi credentials come from the untracked sdkconfig.local and are never
 *   logged. With no credentials the firmware starts nothing and says so.
 * - Trusted, isolated network only: no authentication, no encryption.
 */
#include <string.h>

#include "board/e9p_board.h"
#include "e9p_esp.h"
#include "e9p_led.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "nvs_flash.h"

#define TAG "e9p-main"

#ifndef E9P_FW_VERSION
#define E9P_FW_VERSION "unknown"
#endif

#define WIFI_RETRY_MS 3000u

static e9p_board g_board;
static e9p_board_sim g_sim;
static esp_timer_handle_t g_retry;
static int g_server_started;

static uint64_t clock_ms(void *user)
{
    (void)user;
    return (uint64_t)esp_timer_get_time() / 1000u;
}

/* Runs on the server task, after the engine: delivers a pending LED request
 * to the (simulated) port and refreshes the observed state. Never blocks. */
static void board_hook(void *ctx)
{
    e9p_board_poll((e9p_board *)ctx);
}

static void start_server(void)
{
    static char sdk[40];
    e9p_board_port port;
    e9p_board_info info;
    e9p_esp_config sc;
    const char *idf = esp_get_idf_version();
    size_t n;

    if (g_server_started)
        return;
    n = strlen("ESP-IDF ");
    memcpy(sdk, "ESP-IDF ", n);
    strncpy(sdk + n, idf, sizeof sdk - n - 1);
    sdk[sizeof sdk - 1] = '\0';

    if (e9p_led_port(&port) == ESP_OK) {
        ESP_LOGI(TAG, "LED port: onboard WS2812 via RMT");
    } else {
        ESP_LOGW(TAG, "LED port: SIMULATION (no output is driven)");
        memset(&g_sim, 0, sizeof g_sim);
        g_sim.now_ms = clock_ms;
        port = e9p_board_sim_port(&g_sim);
    }
    info.fw_version = E9P_FW_VERSION;
    info.sdk_version = sdk;
    info.msize = CONFIG_E9P_MSIZE_MAX;
    info.max_fids = CONFIG_E9P_MAX_FIDS;
    if (e9p_board_init(&g_board, &port, &info) != 0) {
        ESP_LOGE(TAG, "board init failed");
        return;
    }
    memset(&sc, 0, sizeof sc);
    sc.provider = &e9p_board_provider;
    sc.provider_ctx = &g_board;
    sc.loop_hook = board_hook;
    sc.hook_ctx = &g_board;
    if (e9p_esp_start(&sc) == ESP_OK)
        g_server_started = 1;
    else
        ESP_LOGE(TAG, "server start failed");
}

static void retry_cb(void *arg)
{
    (void)arg;
    esp_wifi_connect();
}

static void on_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg;
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_START) {
        esp_wifi_connect();
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        const wifi_event_sta_disconnected_t *d = data;
        ESP_LOGW(TAG, "Wi-Fi disconnected (reason %d), retry in %u ms",
                 d ? (int)d->reason : -1, (unsigned)WIFI_RETRY_MS);
        esp_timer_start_once(g_retry, (uint64_t)WIFI_RETRY_MS * 1000u);
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        const ip_event_got_ip_t *e = data;
        ESP_LOGI(TAG, "got IPv4 " IPSTR, IP2STR(&e->ip_info.ip));
        start_server();
    }
}

/* noipa: the compiler must not fold the empty default credentials at build
 * time. Otherwise the whole Wi-Fi and server path is dropped from the image
 * and the reported size, RAM and stack would describe a stub. */
__attribute__((noipa)) static size_t cfg_len(const char *s)
{
    return strlen(s);
}

static esp_err_t wifi_start(void)
{
    wifi_init_config_t init = WIFI_INIT_CONFIG_DEFAULT();
    wifi_config_t wc;
    const char *ssid = CONFIG_E9P_WIFI_SSID;
    const char *pass = CONFIG_E9P_WIFI_PASSWORD;
    esp_timer_create_args_t ta;
    esp_err_t e;

    if (cfg_len(ssid) == 0) {
        ESP_LOGW(TAG, "no Wi-Fi credentials configured (sdkconfig.local): "
                      "Wi-Fi and the 9P server are NOT started");
        return ESP_ERR_NOT_FOUND;
    }
    /* Secure by default: no open networks, and the length limits of WPA2. */
    if (cfg_len(ssid) > sizeof wc.sta.ssid || cfg_len(pass) < 8 ||
        cfg_len(pass) >= sizeof wc.sta.password) {
        ESP_LOGE(TAG, "Wi-Fi configuration rejected: SSID up to 32 bytes and "
                      "a WPA2 password of 8 to 63 bytes are required "
                      "(open networks are refused)");
        return ESP_ERR_INVALID_ARG;
    }
    memset(&ta, 0, sizeof ta);
    ta.callback = retry_cb;
    ta.name = "wifi_retry";
    e = esp_timer_create(&ta, &g_retry);
    if (e != ESP_OK)
        return e;
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    esp_netif_create_default_wifi_sta();
    ESP_ERROR_CHECK(esp_wifi_init(&init));
    /* Credentials stay in RAM: nothing is written to flash by the driver. */
    ESP_ERROR_CHECK(esp_wifi_set_storage(WIFI_STORAGE_RAM));
    ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID,
                                               on_event, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP,
                                               on_event, NULL));
    memset(&wc, 0, sizeof wc);
    memcpy(wc.sta.ssid, ssid, cfg_len(ssid));
    memcpy(wc.sta.password, pass, cfg_len(pass));
    wc.sta.threshold.authmode = WIFI_AUTH_WPA2_PSK;
    wc.sta.pmf_cfg.capable = true;
    wc.sta.pmf_cfg.required = false;
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &wc));
    memset(&wc, 0, sizeof wc); /* do not leave the secret on the stack */
    /* A server must be reachable at any time: no modem sleep. */
    ESP_ERROR_CHECK(esp_wifi_set_ps(WIFI_PS_NONE));
    ESP_ERROR_CHECK(esp_wifi_start());
    return ESP_OK;
}

void app_main(void); /* called by ESP-IDF; declared for -Wmissing-prototypes */

void app_main(void)
{
    esp_err_t e;

    /* The Wi-Fi driver prints the SSID at INFO level when it connects. */
    esp_log_level_set("wifi", ESP_LOG_WARN);

    ESP_LOGI(TAG, "embedded-9p %s, %s", E9P_FW_VERSION, esp_get_idf_version());
    ESP_LOGW(TAG, "plain 9P2000, no authentication, no encryption: trusted "
                  "isolated network only");

    e = nvs_flash_init();
    if (e == ESP_ERR_NVS_NO_FREE_PAGES || e == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        /* Erasing is destructive and needs the owner's approval (AGENTS.md). */
        ESP_LOGE(TAG, "NVS needs an erase, which is not done automatically; "
                      "see docs/esp32.md");
        return;
    }
    ESP_ERROR_CHECK(e);
    if (wifi_start() != ESP_OK)
        ESP_LOGW(TAG, "network not started; idle");
}
