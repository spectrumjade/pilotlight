# pl_core: Pilot Light's pure logic. No ESP-IDF headers allowed in here, so
# every module is also built and tested on the host (test/host).
idf_component_register(
    SRCS "src/pl_backoff.c"
    INCLUDE_DIRS "include"
)
