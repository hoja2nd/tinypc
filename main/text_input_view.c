#include "text_editor.h"

#include <stdio.h>
#include <string.h>
#include "board.h"
#include "display.h"

enum { BG = 0x1083, PANEL = 0x2126, TEXT = 0xffff, MUTED = 0xb5f7, ACCENT = 0x6ef5, MARGIN = 8 };

static void line(int y, const char *value, uint16_t color)
{
    ESP_ERROR_CHECK(display_text(MARGIN, y, value, color, BG));
}

void text_editor_draw(const text_editor_t *editor, bool masked, const char *notice)
{
    const int width = BOARD_LCD_WIDTH - 2 * MARGIN;
    const char *mode = editor->extra_symbols ? "Extra symbols" : editor->symbols ? "123 and symbols" :
                       editor->uppercase ? "Uppercase" : "Lowercase";
    ESP_ERROR_CHECK(display_fill(MARGIN, 31, width, 8, BG));
    line(31, mode, ACCENT);
    char preview[37];
    text_editor_preview(editor, masked, preview, sizeof(preview) - 1);
    size_t length = strlen(preview);
    preview[length] = '_';
    preview[length + 1] = '\0';
    const char *cursor = preview;
    ESP_ERROR_CHECK(display_utf8_line(MARGIN, 41, width, &cursor, TEXT, BG));

    const char *choices = text_editor_candidates(editor);
    int left = text_editor_left_count(editor);
    char group[14];
    ESP_ERROR_CHECK(display_fill(MARGIN, 60, 108, 24, PANEL));
    ESP_ERROR_CHECK(display_fill(124, 60, 108, 24, PANEL));
    ESP_ERROR_CHECK(display_text(13, 64, "L", ACCENT, PANEL));
    snprintf(group, sizeof(group), "%.*s", left, choices);
    ESP_ERROR_CHECK(display_text(13, 74, group, TEXT, PANEL));
    ESP_ERROR_CHECK(display_text(129, 64, "R", ACCENT, PANEL));
    snprintf(group, sizeof(group), "%.*s", editor->count - left, choices + left);
    ESP_ERROR_CHECK(display_text(129, 74, group, TEXT, PANEL));

    ESP_ERROR_CHECK(display_fill(MARGIN, 89, width, 8, BG));
    const char *hint = editor->delete_on_release ? "Release: delete   Keep: finish" : "Tap L/R: choose a group";
    line(89, notice ? notice : hint, ACCENT);
    line(99, "Hold L: undo   Hold R: space", MUTED);
    line(109, "Both tap: mode   Both hold: case", MUTED);
    line(119, "Hold L 1.4s at full group: finish", MUTED);
}
