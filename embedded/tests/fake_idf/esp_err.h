/* Fake ESP-IDF header for host tests of embedded/esp32/components/e9p_led.
 * Declares only what e9p_led.c uses, with the same names and types as
 * ESP-IDF 5.5.6/6.0.2. The real headers are checked by the firmware builds. */
#ifndef FAKE_ESP_ERR_H
#define FAKE_ESP_ERR_H
typedef int esp_err_t;
#define ESP_OK 0
#define ESP_FAIL -1
#define ESP_ERR_NO_MEM 0x101
#define ESP_ERR_INVALID_ARG 0x102
#define ESP_ERR_INVALID_STATE 0x103
#define ESP_ERR_NOT_SUPPORTED 0x106
#define ESP_ERR_TIMEOUT 0x107
const char *esp_err_to_name(esp_err_t code);
#endif
