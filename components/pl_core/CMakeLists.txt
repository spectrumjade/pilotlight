# pl_core: Pilot Light's pure logic. No ESP-IDF headers allowed in here (cJSON
# and MicroLink's pure ml_routes.c are the only dependencies), so every module
# is also built and tested on the host (test/host).
idf_component_register(
    SRCS "src/pl_backoff.c"
         "src/pl_errors.c"
         "src/pl_text.c"
         "src/pl_routes.c"
         "src/pl_settings_schema.c"
         "src/pl_ipaddr.c"
         "src/pl_webcheck.c"
         "src/pl_ratelimit.c"
         "src/pl_session.c"
         "src/pl_logring.c"
         "src/pl_password.c"
         "src/pl_pbkdf2.c"
         "src/pl_appimg.c"
         "src/pl_ladder.c"
         "src/pl_led.c"
         "src/pl_improv.c"
         "src/pl_doh.c"
         "src/pl_clock.c"
         "src/pl_netbrowse.c"
         "src/pl_uplink_pick.c"
    INCLUDE_DIRS "include"
    REQUIRES microlink
)
