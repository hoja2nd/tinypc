#include "text_editor.h"

#include <stdio.h>
#include <string.h>
#include "board.h"
#include "display.h"
#include "ui.h"

void text_editor_draw(const text_editor_t *editor, bool masked, const char *notice)
{
    const int width = BOARD_LCD_WIDTH - 2 * UI_MARGIN;
    const char *mode = editor->extra_symbols ? "Extra symbols" : editor->symbols ? "123 and symbols" :
                       editor->uppercase ? "Uppercase" : "Lowercase";
    ui_line(UI_MARGIN, 28, width, mode, UI_ACCENT, UI_BG);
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
    char group[14];
    const int counts[] = {left, editor->count - left};
    for (int side = 0; side < 2; ++side) {
        int x = UI_MARGIN + 116 * side;
        uint16_t bg = counts[side] ? UI_PANEL : UI_BG;
        ESP_ERROR_CHECK(display_fill(x, 84, 108, 28, bg));
        snprintf(group, sizeof(group), "%.*s", counts[side], choices + (side ? left : 0));
        ui_line(x + 2, 90, 104, group, UI_TEXT, bg);
    }
    ui_line(UI_MARGIN, 117, width, notice ? notice : editor->delete_on_release ? "Delete pending" : "",
            UI_ACCENT, UI_BG);
}
