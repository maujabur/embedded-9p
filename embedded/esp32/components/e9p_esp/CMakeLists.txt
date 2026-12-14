idf_component_register(
    SRCS "e9p_esp.c"
    INCLUDE_DIRS "include"
    REQUIRES e9p
    PRIV_REQUIRES lwip esp_timer esp_system freertos log heap
)
target_compile_options(${COMPONENT_LIB} PRIVATE
    -Wall -Wextra -Wconversion -Wshadow -Wstrict-prototypes
    -Wmissing-prototypes -Werror)
