#pragma once

// Verified on the original ESP32 T-Display compatible board in landscape.
enum {
    BOARD_LCD_MOSI = 19,
    BOARD_LCD_SCLK = 18,
    BOARD_LCD_CS = 5,
    BOARD_LCD_DC = 16,
    BOARD_LCD_RESET = 23,
    BOARD_LCD_BACKLIGHT = 4,
    BOARD_BUTTON_LEFT = 0,
    BOARD_BUTTON_RIGHT = 35,
    BOARD_LCD_WIDTH = 240,
    BOARD_LCD_HEIGHT = 135,
    BOARD_LCD_X_GAP = 40,
    BOARD_LCD_Y_GAP = 53,
};
