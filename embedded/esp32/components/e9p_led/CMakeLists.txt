idf_component_register(
    SRCS "e9p_led.c"
    INCLUDE_DIRS "include"
    REQUIRES e9p
    PRIV_REQUIRES esp_driver_rmt esp_timer log
)
target_compile_options(${COMPONENT_LIB} PRIVATE
    -Wall -Wextra -Wconversion -Wshadow -Wstrict-prototypes
    -Wmissing-prototypes -Werror)
