#include "ui.h"

#include "board.h"
#include "display.h"

void ui_clear(void)
{
    ESP_ERROR_CHECK(display_fill(0, 0, BOARD_LCD_WIDTH, BOARD_LCD_HEIGHT, UI_BG));
}

void ui_title(const char *text)
{
    ESP_ERROR_CHECK(display_text_scaled(UI_MARGIN, 4, text, 2, UI_TEXT, UI_BG));
}

void ui_line(int x, int y, int width, const char *text, uint16_t ink, uint16_t background)
{
    ESP_ERROR_CHECK(display_ui_line(x, y, width, &text, ink, background));
}

void ui_row(int x, int y, int width, int height, const char *text, bool selected)
{
    uint16_t background = selected ? UI_SELECTED : UI_BG;
    ESP_ERROR_CHECK(display_fill(x, y, width, height, background));
    if (text) {
        ui_line(x + 7, y + (height - 16) / 2, width - 14, text, UI_TEXT, background);
    }
}
