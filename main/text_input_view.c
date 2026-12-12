#include "text_editor.h"

#include <stdio.h>
#include <string.h>
#include "board.h"
#include "display.h"
#include "ui.h"

static void draw_morse(const text_editor_t *e, bool masked, const char *notice)
{
    if (e->mode_menu) {
        const char *items[] = {"Submit", "Continue", e->mode == TEXT_UPPER ? "Lowercase" : "Uppercase",
                               "Symbols", "Back"};
        for (int i = 0; i < MORSE_MENU_COUNT; i++)
            ui_row(8, 26+i*21, 224, 20, ui_tr(items[i]), i == e->mode_choice);
        return;
    }
    if (e->symbol_menu) {
        for (int i = 0; i < 32; i++) {
            char label[2] = {text_ascii_symbols[i], 0};
            int x = 8+(i%8)*28, y = 28+(i/8)*26;
            uint16_t bg = i == e->mode_choice ? UI_SELECTED : UI_PANEL;
            ESP_ERROR_CHECK(display_fill(x, y, 26, 23, bg));
            ui_line(x+9, y+3, 16, label, UI_TEXT, bg);
        }
        return;
    }
    char text[57], choices[57], status[32];
    bool upper = e->mode == TEXT_UPPER;
    size_t n = strlen(e->code);
    text_editor_preview(e, masked, text, sizeof text - 1);
    strcat(text, "_");
    const char *cursor = text;
    ESP_ERROR_CHECK(display_ui_line(8, 27, 224, &cursor, UI_TEXT, UI_BG));
    ESP_ERROR_CHECK(display_ui_line(8, 43, 224, &cursor, UI_TEXT, UI_BG));
    snprintf(status, sizeof status, "%s   %u/%u", upper ? "ABC" : "abc", e->length, e->limit);
    ui_line(8, 62, 224, status, UI_MUTED, UI_BG);
    char decoded = morse_decode(e->code, upper);
    snprintf(status, sizeof status, "%.*s  %s%c", (int)n, masked ? "*******" : e->code,
             n ? "> " : "", !n ? ' ' : masked ? '*' : decoded ? decoded : '?');
    ESP_ERROR_CHECK(display_fill(8, 80, 224, 16, UI_PANEL));
    ESP_ERROR_CHECK(display_text_scaled(12, 80, status, 2, UI_ACCENT, UI_PANEL));
    const char *error = e->morse_notice == MORSE_PENDING ? "Confirm letter first" :
                        e->morse_notice == MORSE_INVALID ? "Invalid code" :
                        e->morse_notice == MORSE_TOO_LONG ? "Code is full" : NULL;
    if (!masked) {
        if (!morse_candidates(e->code, upper, choices, sizeof choices)) error = "Invalid code";
    } else choices[0] = 0;
    cursor = choices;
    ESP_ERROR_CHECK(display_ui_line(8, 99, 224, &cursor, UI_TEXT, UI_BG));
    ui_line(8, 116, 224, error ? ui_tr(error) : notice ? notice : cursor, UI_ACCENT, UI_BG);
}

void text_editor_draw(const text_editor_t *editor, bool masked, const char *notice)
{
    static unsigned last_layout;
    unsigned layout = editor->symbol_menu ? 3 : editor->mode_menu ? 2 : editor->morse ? 1 : 0;
    const int width = BOARD_LCD_WIDTH - 2 * UI_MARGIN;
    if (last_layout != layout) {
        ESP_ERROR_CHECK(display_fill(0, UI_HEADER, BOARD_LCD_WIDTH, BOARD_LCD_HEIGHT - UI_HEADER, UI_BG));
    }
    last_layout = layout;
    if (editor->morse) {
        draw_morse(editor, masked, notice);
        return;
    }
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
