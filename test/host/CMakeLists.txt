# Pilot Light host unit tests: the pure-C modules in components/pl_core.
# No hardware or ESP-IDF needed:
#   cmake -S test/host -B build-host
#   cmake --build build-host && ctest --test-dir build-host --output-on-failure
cmake_minimum_required(VERSION 3.16)
project(pilotlight_host_tests C)
set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)

set(PL_CORE ${CMAKE_CURRENT_LIST_DIR}/../../components/pl_core)
set(ML_DIR  ${CMAKE_CURRENT_LIST_DIR}/../../third_party/microlink/components/microlink)

# cJSON: -DCJSON_DIR=<dir with cJSON.c>, else ESP-IDF's copy, else a pinned download.
if(NOT CJSON_DIR AND DEFINED ENV{IDF_PATH} AND EXISTS "$ENV{IDF_PATH}/components/json/cJSON/cJSON.c")
  set(CJSON_DIR "$ENV{IDF_PATH}/components/json/cJSON")
endif()
if(NOT CJSON_DIR)
  include(FetchContent)
  FetchContent_Declare(cjson
    URL https://github.com/DaveGamble/cJSON/archive/refs/tags/v1.7.18.tar.gz
    URL_HASH SHA256=3aa806844a03442c00769b83e99970be70fbef03735ff898f4811dd03b9f5ee5)
  FetchContent_Populate(cjson)
  set(CJSON_DIR ${cjson_SOURCE_DIR})
endif()
if(NOT EXISTS "${CJSON_DIR}/cJSON.c")
  message(FATAL_ERROR "cJSON.c not found in ${CJSON_DIR}")
endif()
if(NOT EXISTS "${ML_DIR}/src/ml_routes.c")
  message(FATAL_ERROR "MicroLink submodule missing: git submodule update --init --recursive")
endif()

add_compile_options(-Wall -Wextra -Werror -Wshadow -Wno-unused-parameter -g
                    -fsanitize=address,undefined -fno-sanitize-recover=all
                    -fno-omit-frame-pointer)
add_link_options(-fsanitize=address,undefined)
include_directories(${PL_CORE}/include ${CMAKE_CURRENT_LIST_DIR}/include
                    ${CJSON_DIR} ${ML_DIR}/include)

# Third-party code: built with the sanitizers but not held to our warnings.
add_library(cjson STATIC ${CJSON_DIR}/cJSON.c)
target_compile_options(cjson PRIVATE -w)
add_library(ml_routes STATIC ${ML_DIR}/src/ml_routes.c)
target_compile_options(ml_routes PRIVATE -Wno-error)

set(PL_CORE_SRCS
  ${PL_CORE}/src/pl_errors.c
  ${PL_CORE}/src/pl_text.c
  ${PL_CORE}/src/pl_routes.c
  ${PL_CORE}/src/pl_settings_schema.c
  ${PL_CORE}/src/pl_ipaddr.c
  ${PL_CORE}/src/pl_webcheck.c
  ${PL_CORE}/src/pl_ratelimit.c
  ${PL_CORE}/src/pl_session.c
  ${PL_CORE}/src/pl_logring.c
  ${PL_CORE}/src/pl_password.c
  ${PL_CORE}/src/pl_pbkdf2.c
  ${PL_CORE}/src/pl_appimg.c
  ${PL_CORE}/src/pl_ladder.c
  ${PL_CORE}/src/pl_led.c
  ${PL_CORE}/src/pl_improv.c
  ${PL_CORE}/src/pl_doh.c
  ${PL_CORE}/src/pl_clock.c
  ${PL_CORE}/src/pl_netbrowse.c)
add_library(pl_core STATIC ${PL_CORE_SRCS})
target_link_libraries(pl_core PUBLIC ml_routes cjson m)

enable_testing()

# pl_add_test(<name> <sources...>): one executable per test file.
function(pl_add_test name)
    add_executable(test_${name} ${ARGN})
    target_link_libraries(test_${name} PRIVATE pl_core)
    add_test(NAME ${name} COMMAND test_${name})
endfunction()

pl_add_test(backoff test_backoff.c ${PL_CORE}/src/pl_backoff.c)
pl_add_test(text test_text.c)
pl_add_test(routes test_routes.c)
pl_add_test(settings test_settings.c)
pl_add_test(web test_web.c)
pl_add_test(pbkdf2 test_pbkdf2.c)
pl_add_test(appimg test_appimg.c)
pl_add_test(recovery test_recovery.c)
pl_add_test(doh test_doh.c)
pl_add_test(clock test_clock.c)
pl_add_test(netbrowse test_netbrowse.c)
pl_add_test(uplink_pick test_uplink_pick.c ${PL_CORE}/src/pl_uplink_pick.c)
