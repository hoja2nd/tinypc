#include "text_editor.h"

#include <stdio.h>
#include <string.h>
#include "board.h"
#include "display.h"
#include "ui.h"

void text_editor_draw(const text_editor_t *editor, bool masked, const char *notice)
{
    static bool mode_was_open;
    const int width = BOARD_LCD_WIDTH - 2 * UI_MARGIN;
    if (mode_was_open != editor->mode_menu) {
        ESP_ERROR_CHECK(display_fill(0, UI_HEADER, BOARD_LCD_WIDTH, BOARD_LCD_HEIGHT - UI_HEADER, UI_BG));
    }
    mode_was_open = editor->mode_menu;
    if (editor->mode_menu) {
        for (unsigned mode = 0; mode < TEXT_MODE_COUNT; ++mode) {
            ui_row(UI_MARGIN, 29 + mode * 25, width, 24, ui_tr(text_editor_mode_name(mode)), mode == editor->mode_choice);
        }
        return;
    }
    ui_line(UI_MARGIN, 28, width, ui_tr(text_editor_mode_name(editor->mode)), UI_ACCENT, UI_BG);
    char preview[57];
    text_editor_preview(editor, masked, preview, sizeof(preview) - 1);
    size_t length = strlen(preview);
    preview[length] = '_';
    preview[length + 1] = '\0';
    const char *cursor = preview;
    ESP_ERROR_CHECK(display_ui_line(UI_MARGIN, 47, width, &cursor, UI_TEXT, UI_BG));
    ESP_ERROR_CHECK(display_ui_line(UI_MARGIN, 63, width, &cursor, UI_TEXT, UI_BG));

    const char *choices = text_editor_candidates(editor);
    int left = text_editor_left_count(editor);
    char group[48];
    const int counts[] = {left, editor->count - left};
    for (int side = 0; side < 2; ++side) {
        int x = UI_MARGIN + 116 * side;
        uint16_t bg = counts[side] ? UI_PANEL : UI_BG;
        ESP_ERROR_CHECK(display_fill(x, 82, 108, 34, bg));
        snprintf(group, sizeof(group), "%.*s", counts[side], choices + (side ? left : 0));
        const char *items = group;
        ESP_ERROR_CHECK(display_ui_line(x + 2, counts[side] > 13 ? 83 : 90, 104, &items, UI_TEXT, bg));
        if (*items) {
            ESP_ERROR_CHECK(display_ui_line(x + 2, 99, 104, &items, UI_TEXT, bg));
        }
    }
    ui_line(UI_MARGIN, 117, width, notice ? notice : editor->delete_on_release ? ui_tr("Delete pending") : "",
            UI_ACCENT, UI_BG);
}
