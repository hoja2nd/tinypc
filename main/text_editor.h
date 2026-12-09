#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum { TEXT_EDITOR_LIMIT = 256 };

typedef struct {
    char text[TEXT_EDITOR_LIMIT + 1];
    uint16_t length;
    uint8_t first;
    uint8_t count;
    bool symbols;
    bool uppercase;
} text_editor_t;

void text_editor_start(text_editor_t *editor);
bool text_editor_set(text_editor_t *editor, const char *value);
void text_editor_preview(const text_editor_t *editor, bool masked, char *output, size_t capacity);
const char *text_editor_candidates(const text_editor_t *editor);
uint8_t text_editor_left_count(const text_editor_t *editor);
bool text_editor_is_root(const text_editor_t *editor);
bool text_editor_pick(text_editor_t *editor, bool right);
bool text_editor_space(text_editor_t *editor);
void text_editor_undo(text_editor_t *editor);
void text_editor_toggle_symbols(text_editor_t *editor);
void text_editor_toggle_case(text_editor_t *editor);
