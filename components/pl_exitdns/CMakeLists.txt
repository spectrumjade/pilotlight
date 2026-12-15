# pl_exitdns: DNS for tailnet clients that use the device as their exit node
# (docs/DESIGN.md 4.6). Parsing is pl_core's pl_doh.
idf_component_register(
    SRCS "src/pl_exitdns.c"
    INCLUDE_DIRS "include"
    REQUIRES esp_common
    PRIV_REQUIRES pl_core pl_ts lwip esp_timer esp_hw_support
)
