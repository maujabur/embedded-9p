/* The configuration the firmware is built with by default (Kconfig defaults
 * of components/e9p_led), so the adapter under test is the shipped one. */
#ifndef FAKE_SDKCONFIG_H
#define FAKE_SDKCONFIG_H
#define CONFIG_E9P_LED_ENABLE 1
#define CONFIG_E9P_LED_GPIO 21
#define CONFIG_E9P_LED_ORDER_GRB 1
#define CONFIG_E9P_LED_ON_R 255
#define CONFIG_E9P_LED_ON_G 255
#define CONFIG_E9P_LED_ON_B 255
#define CONFIG_E9P_LED_BRIGHTNESS_CAP 16
#define CONFIG_E9P_LED_MIN_INTERVAL_MS 20
#define CONFIG_E9P_LED_TX_TIMEOUT_MS 20
#endif
