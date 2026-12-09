if(CONFIG_TINYPC_DIAGNOSTICS)
    set(app_sources "bringup.c")
else()
    set(app_sources "shell.c" "button_events.c" "button_gesture.c" "text_editor.c" "input_history.c" "storage.c" "quickdraw.c" "chess_app.cpp")
endif()
if(CONFIG_TINYPC_PLATFORM_TESTS)
    list(APPEND app_sources "platform_test.c")
endif()

idf_component_register(
    SRCS ${app_sources} "buttons.c" "display.c" "utf8.c"
    INCLUDE_DIRS "."
    EMBED_FILES "assets/tiny_hangul.font"
    PRIV_REQUIRES app_update bootloader_support esp_driver_gpio esp_driver_ledc esp_driver_spi esp_lcd esp_timer spi_flash nvs_flash
)

if(CONFIG_PARTITION_TABLE_CUSTOM_FILENAME STREQUAL "partitions-16mb.csv")
    # Build a provisioning image separately from firmware to protect live files on updates.
    set(empty_fs "${CMAKE_CURRENT_BINARY_DIR}/empty_fs")
    file(MAKE_DIRECTORY "${empty_fs}")
    littlefs_create_partition_image(tinypc_fs "${empty_fs}")
endif()
