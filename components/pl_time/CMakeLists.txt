# pl_time: the wall clock, kept by lwIP's SNTP client (docs/DESIGN.md 3.4).
idf_component_register(
    SRCS "src/pl_time.c"
    INCLUDE_DIRS "include"
    REQUIRES esp_event
    PRIV_REQUIRES pl_core pl_uplink lwip esp_timer esp_app_format
)

# Only believe answers from the server asked, to the request sent. By default
# lwIP takes any NTP packet that reaches the client's port.
idf_component_get_property(lwip_lib lwip COMPONENT_LIB)
target_compile_definitions(${lwip_lib} PRIVATE SNTP_CHECK_RESPONSE=2)
