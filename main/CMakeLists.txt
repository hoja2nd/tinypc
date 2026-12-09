if(CONFIG_TINYPC_DIAGNOSTICS)
    set(app_sources "bringup.c")
else()
    set(app_sources "shell.c" "button_events.c" "button_gesture.c" "text_editor.c")
endif()

idf_component_register(
    SRCS ${app_sources} "buttons.c" "display.c"
    INCLUDE_DIRS "."
    PRIV_REQUIRES esp_driver_gpio esp_driver_ledc esp_driver_spi esp_lcd esp_timer spi_flash nvs_flash
)
