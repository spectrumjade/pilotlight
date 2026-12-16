# Pilot Light: Tailscale subnet router / exit node firmware for ESP32-S3.
cmake_minimum_required(VERSION 3.16)

# MicroLink (git submodule, fork branch `pilotlight`). Its component lives at
# third_party/microlink/components/microlink.
set(EXTRA_COMPONENT_DIRS "${CMAKE_CURRENT_LIST_DIR}/third_party/microlink/components")

if(NOT EXISTS "${CMAKE_CURRENT_LIST_DIR}/third_party/microlink/components/microlink/CMakeLists.txt")
    message(FATAL_ERROR "MicroLink submodule missing: run `git submodule update --init --recursive`")
endif()

# Optional, git-ignored developer overrides (e.g. log levels). Like every
# sdkconfig defaults file it only applies when sdkconfig is (re)created:
# delete sdkconfig or run `idf.py fullclean` after editing it. Never put
# credentials here either: Pilot Light takes them at runtime only.
if(EXISTS "${CMAKE_CURRENT_LIST_DIR}/sdkconfig.local")
    if(NOT SDKCONFIG_DEFAULTS)
        if(DEFINED ENV{SDKCONFIG_DEFAULTS})
            set(SDKCONFIG_DEFAULTS "$ENV{SDKCONFIG_DEFAULTS}")
        else()
            set(SDKCONFIG_DEFAULTS "sdkconfig.defaults")
        endif()
    endif()
    list(APPEND SDKCONFIG_DEFAULTS "sdkconfig.local")
endif()

# The version comes from the git tags (docs/RELEASING.md). It is read when CMake
# configures, so configure again after a commit or a checkout.
find_package(Python3 REQUIRED COMPONENTS Interpreter)
execute_process(COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_LIST_DIR}/tools/version.py"
                OUTPUT_VARIABLE PROJECT_VER OUTPUT_STRIP_TRAILING_WHITESPACE
                COMMAND_ERROR_IS_FATAL ANY)
if(EXISTS "${CMAKE_CURRENT_LIST_DIR}/.git/logs/HEAD")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${CMAKE_CURRENT_LIST_DIR}/.git/logs/HEAD")
endif()

include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(pilotlight)

# The packet path at -O2, everything else at -Os (sdkconfig.defaults). At -O2
# GCC also warns about MicroLink's intended strncpy() truncations.
foreach(component lwip microlink esp_netif pl_uplink)
    idf_component_get_property(component_lib ${component} COMPONENT_LIB)
    target_compile_options(${component_lib} PRIVATE -O2 -Wno-error=stringop-truncation)
endforeach()

# Fail the build if the app image uses more than 85% of an OTA slot, so there
# is always room to ship a fix over the air.
idf_build_get_property(python PYTHON)
add_custom_target(pl_size_check ALL
    COMMAND ${python} "${CMAKE_CURRENT_LIST_DIR}/tools/check_app_size.py"
            --bin "${CMAKE_BINARY_DIR}/${CMAKE_PROJECT_NAME}.bin"
            --partitions "${CMAKE_CURRENT_LIST_DIR}/partitions.csv"
            --slot ota_0 --limit-percent 85
    COMMENT "Checking app size against the OTA slot (85% limit)"
    VERBATIM)
add_dependencies(pl_size_check gen_project_binary)
