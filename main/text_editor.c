#include "text_editor.h"

#include <string.h>
#include "utf8.h"

static const char lower[] = "abcdefghijklmnopqrstuvwxyz";
static const char upper[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZ";
static const char symbols[] = "0123456789.,!?@#$%&*+-=/:_";

enum { ALPHABET_SIZE = sizeof(lower) - 1 };
_Static_assert(sizeof(lower) == sizeof(upper) && sizeof(lower) == sizeof(symbols), "same group size");

static void reset_candidates(text_editor_t *editor)
{
    editor->first = 0;
    editor->count = ALPHABET_SIZE;
}

void text_editor_start(text_editor_t *editor)
{
    *editor = (text_editor_t){0};
    reset_candidates(editor);
}

bool text_editor_set(text_editor_t *editor, const char *value)
{
    size_t length = strnlen(value, sizeof(editor->text));
    if (length > TEXT_EDITOR_LIMIT) {
        return false;
    }
    const char *cursor = value;
    while (*cursor) {
        const char *start = cursor;
        if (utf8_next(&cursor) == 0xFFFD && cursor == start + 1) {
            return false;
        }
    }
    memmove(editor->text, value, length + 1);
    editor->length = length;
    reset_candidates(editor);
    return true;
}

void text_editor_preview(const text_editor_t *editor, bool masked, char *output, size_t capacity)
{
    if (capacity == 0) {
        return;
    }
    if (masked) {
        const char *cursor = editor->text;
        size_t count = 0;
        while (*cursor && count + 1 < capacity) {
            utf8_next(&cursor);
            output[count++] = '*';
        }
        output[count] = '\0';
    } else {
        const char *start = editor->text;
        while ((size_t)(editor->text + editor->length - start) >= capacity) {
            utf8_next(&start);
        }
        memcpy(output, start, editor->text + editor->length - start + 1);
    }
}

const char *text_editor_candidates(const text_editor_t *editor)
{
    const char *alphabet = lower;
    if (editor->symbols) {
        alphabet = symbols;
    } else if (editor->uppercase) {
        alphabet = upper;
    }
    return alphabet + editor->first;
}

uint8_t text_editor_left_count(const text_editor_t *editor)
{
    return (editor->count + 1) / 2;
}

bool text_editor_is_root(const text_editor_t *editor)
{
    return editor->count == ALPHABET_SIZE;
}

static bool append(text_editor_t *editor, char value)
{
    reset_candidates(editor);
    if (editor->length == TEXT_EDITOR_LIMIT) {
        return false;
    }
    editor->text[editor->length++] = value;
    editor->text[editor->length] = '\0';
    return true;
}

bool text_editor_pick(text_editor_t *editor, bool right)
{
    uint8_t left_count = text_editor_left_count(editor);
    if (right) {
        editor->first += left_count;
        editor->count -= left_count;
    } else {
        editor->count = left_count;
    }
    return editor->count != 1 || append(editor, *text_editor_candidates(editor));
}

bool text_editor_space(text_editor_t *editor)
{
    return append(editor, ' ');
}

void text_editor_undo(text_editor_t *editor)
{
    if (!text_editor_is_root(editor)) {
        reset_candidates(editor);
    } else if (editor->length > 0) {
        do {
            --editor->length;
        } while (editor->length > 0 && ((unsigned char)editor->text[editor->length] & 0xC0) == 0x80);
        editor->text[editor->length] = '\0';
    }
}

void text_editor_toggle_symbols(text_editor_t *editor)
{
    editor->symbols = !editor->symbols;
    reset_candidates(editor);
}

void text_editor_toggle_case(text_editor_t *editor)
{
    editor->uppercase = !editor->uppercase;
    editor->symbols = false;
    reset_candidates(editor);
}

text_input_action_t text_editor_handle(text_editor_t *editor, button_event_t event)
{
    switch (event) {
    case BUTTON_EVENT_PRESS:
        editor->can_finish_on_hold = text_editor_is_root(editor);
        editor->delete_on_release = false;
        return TEXT_INPUT_KEEP;
    case BUTTON_EVENT_LEFT_HOLD:
        if (editor->can_finish_on_hold) {
            editor->delete_on_release = true;
        } else {
            text_editor_undo(editor);
        }
        return TEXT_INPUT_REDRAW;
    case BUTTON_EVENT_LEFT_EXTENDED:
        if (editor->can_finish_on_hold) {
            editor->delete_on_release = false;
            editor->can_finish_on_hold = false;
            return TEXT_INPUT_FINISH;
        }
        return TEXT_INPUT_KEEP;
    case BUTTON_EVENT_RELEASE:
        editor->can_finish_on_hold = false;
        if (!editor->delete_on_release) {
            return TEXT_INPUT_KEEP;
        }
        editor->delete_on_release = false;
        text_editor_undo(editor);
        return TEXT_INPUT_REDRAW;
    case BUTTON_EVENT_LEFT_TAP:
    case BUTTON_EVENT_RIGHT_TAP:
        return text_editor_pick(editor, event == BUTTON_EVENT_RIGHT_TAP) ? TEXT_INPUT_REDRAW : TEXT_INPUT_FULL;
    case BUTTON_EVENT_RIGHT_HOLD:
        return text_editor_space(editor) ? TEXT_INPUT_REDRAW : TEXT_INPUT_FULL;
    case BUTTON_EVENT_BOTH_TAP:
        text_editor_toggle_symbols(editor);
        return TEXT_INPUT_REDRAW;
    case BUTTON_EVENT_BOTH_HOLD:
        text_editor_toggle_case(editor);
        return TEXT_INPUT_REDRAW;
    default:
        return TEXT_INPUT_KEEP;
    }
}
