# Portable parts, compiled unchanged from the repository tree: the 9P core,
# the connection engine and the logical board provider. No ESP-IDF headers
# are used by these sources; they are wrapped as a component only so the
# build can find them. The repository root is four levels up.
get_filename_component(E9P_ROOT "${CMAKE_CURRENT_LIST_DIR}/../../../.." ABSOLUTE)

idf_component_register(
    SRCS
        "${E9P_ROOT}/src/e9p_codec.c"
        "${E9P_ROOT}/src/e9p_core.c"
        "${E9P_ROOT}/embedded/net/e9p_net.c"
        "${E9P_ROOT}/embedded/board/e9p_board.c"
        "${E9P_ROOT}/embedded/board/e9p_ws2812.c"
    INCLUDE_DIRS
        "${E9P_ROOT}/include"
        "${E9P_ROOT}/embedded"
)

# The same warnings as the host build (Makefile), as errors.
target_compile_options(${COMPONENT_LIB} PRIVATE
    -Wall -Wextra -Wconversion -Wshadow -Wcast-qual -Wstrict-prototypes
    -Wmissing-prototypes -Werror)
