# ESP-IDF project: embedded 9P server, first integration (M003-A).
# Build one SDK per shell and per build directory (docs/esp32.md):
#   idf.py -B build-5.5.6 -DSDKCONFIG=build-5.5.6/sdkconfig \
#          -DSDKCONFIG_DEFAULTS="sdkconfig.defaults" build
cmake_minimum_required(VERSION 3.16)

if(NOT DEFINED SDKCONFIG_DEFAULTS)
    set(SDKCONFIG_DEFAULTS "${CMAKE_CURRENT_LIST_DIR}/sdkconfig.defaults")
endif()
# Local, untracked overrides (Wi-Fi credentials). Never commit this file.
set(_e9p_local "${CMAKE_CURRENT_LIST_DIR}/sdkconfig.local")
if(EXISTS "${_e9p_local}")
    list(APPEND SDKCONFIG_DEFAULTS "${_e9p_local}")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_e9p_local}")
endif()

set(EXTRA_COMPONENT_DIRS "${CMAKE_CURRENT_LIST_DIR}/components")
set(PROJECT_VER "m003a-0")

include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(e9p_esp32)
