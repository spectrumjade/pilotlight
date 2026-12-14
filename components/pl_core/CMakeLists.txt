# pl_core: Pilot Light's pure logic. No ESP-IDF headers allowed in here (cJSON
# and MicroLink's pure ml_routes.c are the only dependencies), so every module
# is also built and tested on the host (test/host).
idf_component_register(
    SRCS "src/pl_backoff.c"
         "src/pl_errors.c"
         "src/pl_text.c"
         "src/pl_routes.c"
         "src/pl_settings_schema.c"
    INCLUDE_DIRS "include"
    REQUIRES json microlink
)
