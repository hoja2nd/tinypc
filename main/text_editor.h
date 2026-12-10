#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "button_gesture.h"

enum { TEXT_EDITOR_LIMIT = 256 };

typedef enum { TEXT_LOWER, TEXT_UPPER, TEXT_SYMBOLS, TEXT_MODE_COUNT } text_mode_t;

typedef struct {
    char text[TEXT_EDITOR_LIMIT + 1];
    uint16_t length;
    uint16_t limit;
    uint8_t first;
    uint8_t count;
    text_mode_t mode;
    uint8_t mode_choice;
    bool mode_menu;
    bool ascii_symbols;
    bool can_finish_on_hold;
    bool delete_on_release;
} text_editor_t;

typedef enum {
    TEXT_INPUT_KEEP,
    TEXT_INPUT_REDRAW,
    TEXT_INPUT_FULL,
    TEXT_INPUT_FINISH,
    TEXT_INPUT_BACK,
} text_input_action_t;

void text_editor_start(text_editor_t *editor);
void text_editor_start_ascii(text_editor_t *editor, uint16_t limit);
bool text_editor_set(text_editor_t *editor, const char *value);
void text_editor_preview(const text_editor_t *editor, bool masked, char *output, size_t capacity);
const char *text_editor_candidates(const text_editor_t *editor);
uint8_t text_editor_left_count(const text_editor_t *editor);
bool text_editor_is_root(const text_editor_t *editor);
bool text_editor_pick(text_editor_t *editor, bool right);
bool text_editor_space(text_editor_t *editor);
void text_editor_undo(text_editor_t *editor);
void text_editor_set_mode(text_editor_t *editor, text_mode_t mode);
const char *text_editor_mode_name(text_mode_t mode);
text_input_action_t text_editor_handle(text_editor_t *editor, button_event_t event);
void text_editor_draw(const text_editor_t *editor, bool masked, const char *notice);
