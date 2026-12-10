#pragma once

#include <stdbool.h>
#include <stdint.h>

typedef enum { UI_ENGLISH, UI_KOREAN, UI_LANGUAGE_COUNT } ui_language_t;

enum {
    UI_BG = 0x10c4, UI_PANEL = 0x1926, UI_SELECTED = 0x23ec,
    UI_TEXT = 0xef7e, UI_MUTED = 0xa595, UI_ACCENT = 0x872f,
    UI_MARGIN = 8, UI_HEADER = 25,
};

void ui_clear(void);
void ui_title(const char *text);
void ui_title_text(const char *text);
void ui_line(int x, int y, int width, const char *text, uint16_t ink, uint16_t background);
void ui_row(int x, int y, int width, int height, const char *text, bool selected);
ui_language_t ui_language(void);
void ui_set_language(ui_language_t language);
const char *ui_tr(const char *text);
