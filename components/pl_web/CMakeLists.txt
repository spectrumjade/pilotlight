# pl_web: HTTP server, sessions, REST API and the embedded UI
# (docs/DESIGN.md section 6).
set(UI_DIR ${CMAKE_CURRENT_LIST_DIR}/../../ui)
set(UI_FILES
    index.html
    app.js
    app.css
    favicon.svg
    vendor/preact.mjs
    vendor/hooks.mjs
    vendor/htm.mjs
    vendor/LICENSES.txt)
set(UI_C ${CMAKE_CURRENT_BINARY_DIR}/pl_web_assets.c)

idf_component_register(
    SRCS "src/pl_web.c"
         "src/pl_web_auth.c"
         "src/pl_web_api.c"
         ${UI_C}
    INCLUDE_DIRS "include"
    PRIV_INCLUDE_DIRS "src"
    REQUIRES esp_http_server
    PRIV_REQUIRES pl_board pl_core pl_settings pl_ts pl_uplink pl_diag pl_exitdns pl_ota pl_recovery pl_time nvs_flash mbedtls
                  esp_timer esp_app_format app_update esp_system esp_hw_support esp_wifi
)

# Gzip the UI into a C table at build time (tools/pack_ui.py).
set(UI_DEPS "")
foreach(f ${UI_FILES})
    list(APPEND UI_DEPS ${UI_DIR}/${f})
endforeach()
idf_build_get_property(python PYTHON)
add_custom_command(
    OUTPUT ${UI_C}
    COMMAND ${python} ${CMAKE_CURRENT_LIST_DIR}/../../tools/pack_ui.py ${UI_C} ${UI_DIR} ${UI_FILES}
    DEPENDS ${UI_DEPS} ${CMAKE_CURRENT_LIST_DIR}/../../tools/pack_ui.py
    COMMENT "Packing the web UI"
    VERBATIM)
add_custom_target(pl_web_ui DEPENDS ${UI_C})
add_dependencies(${COMPONENT_LIB} pl_web_ui)
