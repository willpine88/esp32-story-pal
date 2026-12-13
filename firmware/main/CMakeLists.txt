idf_component_register(
    SRCS
        "main.cpp"
        "app_state.cpp"
        "audio_hw.cpp"
        "audio_player.cpp"
        "battery_mgr.cpp"
        "power_mgr.cpp"
        "debug_http.cpp"
        "net_client.cpp"
        "mission_mgr.cpp"
        "time_of_day.cpp"
        "voice_vad.cpp"
        "ota_updater.cpp"
        "ui.cpp"
        "fonts/font_vn_16.c"
        "fonts/font_vn_20.c"
        "third_party/dr_mp3_impl.c"
    INCLUDE_DIRS "." "third_party"
    REQUIRES esp32_s3_touch_lcd_1_85B bsp_extra
    PRIV_REQUIRES
        esp_timer
        esp_pm
        esp_wifi
        esp_netif
        esp_event
        nvs_flash
        esp_http_client
        esp_http_server
        app_update
        mbedtls
        json
        mdns
)

target_compile_definitions(${COMPONENT_LIB} PRIVATE LV_LVGL_H_INCLUDE_SIMPLE)
set_source_files_properties(
    "third_party/dr_mp3_impl.c"
    PROPERTIES COMPILE_OPTIONS "-Wno-unused-function;-Wno-sign-compare;-Wno-maybe-uninitialized"
)
