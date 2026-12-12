if(CONFIG_TINYPC_DIAGNOSTICS)
    set(app_sources "bringup.c")
else()
    set(app_sources "shell.c" "button_events.c" "button_gesture.c" "text_editor.c" "morse.c" "text_input_view.c" "storage.c" "ui.c" "quickdraw.c" "quickdraw_rank.c" "quickdraw_scene.c" "chess_app.cpp")
endif()
if(CONFIG_TINYPC_NETWORKING)
    list(APPEND app_sources "wifi_service.c" "wifi_app.c" "system_clock.c" "web_app.c" "web_catalog.c"
         "web_document.c" "web_fetch.c" "web_image.c" "weather.c" "weather_api.c")
    list(APPEND app_sources "easymsg_discovery.c" "easymsg_app.c" "easymsg_identity.c" "easymsg_crypto.c"
         "easymsg_service.c" "easymsg_wire.c")
endif()
if(CONFIG_TINYPC_DOOM)
    set(doom_path "${CMAKE_CURRENT_LIST_DIR}/../build-doom-source")
    if(NOT EXISTS "${doom_path}/game_index.h")
        message(FATAL_ERROR "Run python tools/prepare_doom.py <path to DOOM1.WAD> first")
    endif()
    file(GLOB doom_core "${doom_path}/core/p_*.c" "${doom_path}/core/r_*.c")
    foreach(unit doom_map g_game m_random palflash z_zone)
        list(APPEND doom_core "${doom_path}/core/${unit}.c")
    endforeach()
    list(APPEND app_sources ${doom_core} doom/game.c doom/doom_app.c)
endif()
if(CONFIG_TINYPC_PLATFORM_TESTS)
    list(APPEND app_sources "platform_test.c")
endif()
if(CONFIG_TINYPC_NETWORK_TESTS)
    list(APPEND app_sources "wifi_test.c" "web_test.c")
endif()

idf_component_register(
    SRCS ${app_sources} "buttons.c" "display.c" "utf8.c"
    INCLUDE_DIRS "."
    EMBED_FILES "assets/tiny_hangul.font"
    PRIV_REQUIRES app_update bootloader_support esp_driver_gpio esp_driver_ledc esp_driver_spi esp_driver_uart esp_event esp_lcd esp_netif esp_rom esp_timer esp_wifi esp-tls http_parser json spi_flash nvs_flash
)

if(CONFIG_TINYPC_DOOM)
    target_include_directories(${COMPONENT_LIB} PRIVATE "${doom_path}" "${doom_path}/core")
    set_source_files_properties(${doom_core} doom/game.c doom/doom_app.c display.c PROPERTIES COMPILE_OPTIONS "-O2;-fwrapv")
endif()
if(CONFIG_PARTITION_TABLE_CUSTOM_FILENAME STREQUAL "partitions-16mb.csv")
    # Build a provisioning image separately from firmware to protect live files on updates.
    set(empty_fs "${CMAKE_CURRENT_BINARY_DIR}/empty_fs")
    file(MAKE_DIRECTORY "${empty_fs}")
    littlefs_create_partition_image(tinypc_fs "${empty_fs}")
endif()
