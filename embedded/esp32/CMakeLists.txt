# ESP-IDF project: embedded 9P server, first integration (M003-A/B).
#
# Build with tools/build.sh (docs/esp32.md section 8). It gives every build a
# fresh private directory and sdkconfig and verifies the effective Wi-Fi
# values without printing them. Plain idf.py also works for a first build, but
# this file refuses to REUSE a build directory whose configuration inputs
# (the defaults files and the untracked sdkconfig.local) have changed. The
# reason: Kconfig defaults never replace a value that sdkconfig already holds,
# so a stale sdkconfig would silently keep old credentials (found in the
# M003-A review).
cmake_minimum_required(VERSION 3.16)

if(NOT DEFINED SDKCONFIG_DEFAULTS)
    set(SDKCONFIG_DEFAULTS "${CMAKE_CURRENT_LIST_DIR}/sdkconfig.defaults")
endif()
# Local, untracked overrides (Wi-Fi credentials). Never commit this file.
if(NOT DEFINED E9P_LOCAL_CONFIG)
    set(E9P_LOCAL_CONFIG "${CMAKE_CURRENT_LIST_DIR}/sdkconfig.local")
endif()
if(EXISTS "${E9P_LOCAL_CONFIG}")
    list(APPEND SDKCONFIG_DEFAULTS "${E9P_LOCAL_CONFIG}")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${E9P_LOCAL_CONFIG}")
endif()

# ---- configuration input guard (never prints a value) ---------------------
set(_e9p_inputs "")
foreach(_f IN LISTS SDKCONFIG_DEFAULTS)
    get_filename_component(_fa "${_f}" ABSOLUTE BASE_DIR "${CMAKE_CURRENT_LIST_DIR}")
    get_filename_component(_fn "${_fa}" NAME)
    if(EXISTS "${_fa}")
        file(READ "${_fa}" _c)
        string(APPEND _e9p_inputs "[${_fn}]\n${_c}\n")
    else()
        string(APPEND _e9p_inputs "[${_fn}:missing]\n")
    endif()
endforeach()
string(SHA256 _e9p_fp "${_e9p_inputs}")
if(DEFINED SDKCONFIG)
    get_filename_component(_e9p_sc "${SDKCONFIG}" ABSOLUTE BASE_DIR "${CMAKE_CURRENT_LIST_DIR}")
else()
    set(_e9p_sc "${CMAKE_CURRENT_LIST_DIR}/sdkconfig")
endif()
set(_e9p_marker "${CMAKE_BINARY_DIR}/e9p_inputs.sha256")
if(EXISTS "${_e9p_marker}")
    file(READ "${_e9p_marker}" _e9p_old)
    string(STRIP "${_e9p_old}" _e9p_old)
    if(NOT _e9p_old STREQUAL _e9p_fp)
        message(FATAL_ERROR "The configuration inputs (sdkconfig.defaults, overlays or "
            "sdkconfig.local) changed since this build directory was configured, and "
            "an existing sdkconfig would keep the old values. Use a NEW build directory "
            "and a NEW sdkconfig: tools/build.sh does this.")
    endif()
elseif(EXISTS "${_e9p_sc}")
    message(FATAL_ERROR "An sdkconfig already exists for a build directory with no input "
        "record, so its values, possibly credentials, are of unknown origin. Use a NEW "
        "build directory and a NEW sdkconfig: tools/build.sh does this.")
else()
    file(WRITE "${_e9p_marker}" "${_e9p_fp}\n")
endif()

set(EXTRA_COMPONENT_DIRS "${CMAKE_CURRENT_LIST_DIR}/components")
set(PROJECT_VER "m003d-0")

include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(e9p_esp32)
