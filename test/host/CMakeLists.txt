# Pilot Light host unit tests: the pure-C modules in components/pl_core.
# No hardware or ESP-IDF needed:
#   cmake -S test/host -B build-host
#   cmake --build build-host && ctest --test-dir build-host --output-on-failure
cmake_minimum_required(VERSION 3.16)
project(pilotlight_host_tests C)
set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)

set(PL_CORE ${CMAKE_CURRENT_LIST_DIR}/../../components/pl_core)

add_compile_options(-Wall -Wextra -Werror -Wshadow -Wno-unused-parameter -g
                    -fsanitize=address,undefined -fno-sanitize-recover=all
                    -fno-omit-frame-pointer)
add_link_options(-fsanitize=address,undefined)
include_directories(${PL_CORE}/include ${CMAKE_CURRENT_LIST_DIR}/include)

enable_testing()

# pl_add_test(<name> <sources...>): one executable per test file.
function(pl_add_test name)
    add_executable(test_${name} ${ARGN})
    add_test(NAME ${name} COMMAND test_${name})
endfunction()

pl_add_test(backoff test_backoff.c ${PL_CORE}/src/pl_backoff.c)
