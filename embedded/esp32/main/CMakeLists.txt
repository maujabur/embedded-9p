idf_component_register(
    SRCS "main.c"
    INCLUDE_DIRS "."
    PRIV_REQUIRES e9p e9p_esp e9p_led esp_wifi esp_netif esp_event nvs_flash esp_timer
                  esp_system log
)
target_compile_definitions(${COMPONENT_LIB} PRIVATE E9P_FW_VERSION="${PROJECT_VER}")
target_compile_options(${COMPONENT_LIB} PRIVATE
    -Wall -Wextra -Wconversion -Wshadow -Wstrict-prototypes
    -Wmissing-prototypes -Werror)
