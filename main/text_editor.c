#include "text_editor.h"

#include <string.h>
#include "utf8.h"

static const char lower[] = "abcdefghijklmnopqrstuvwxyz";
static const char upper[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZ";
const char text_ascii_symbols[] = "!\"#$%&'()*+,-./:;<=>?@[\\]^_`{|}~";
_Static_assert(sizeof text_ascii_symbols == 33, "all printable ASCII punctuation");
static input_method_t selected;

input_method_t text_input_method(void) { return selected; }
void text_set_input_method(input_method_t method)
{
    selected = method == INPUT_MORSE ? INPUT_MORSE : INPUT_BINARY;
}
static const char symbols[] = "0123456789.,!?@#$%&*+-=/:_";
static const char full_symbols[] = "0123456789.,!?@#$%&*+-=/:_" "\"'()<>[]{}\\^`|;~";

enum { ALPHABET_SIZE = sizeof(lower) - 1 };
_Static_assert(sizeof(lower) == sizeof(upper) && sizeof(lower) == sizeof(symbols), "same group size");

static const char *alphabet(const text_editor_t *editor)
{
    if (editor->mode == TEXT_SYMBOLS) {
        return editor->ascii_symbols ? full_symbols : symbols;
    }
    return editor->mode == TEXT_UPPER ? upper : lower;
}

static unsigned candidate_count(const text_editor_t *editor)
{
    return editor->mode == TEXT_SYMBOLS && editor->ascii_symbols ? sizeof(full_symbols) - 1 : ALPHABET_SIZE;
}

static void reset_candidates(text_editor_t *editor)
{
    editor->first = 0;
    editor->count = candidate_count(editor);
}

void text_editor_start(text_editor_t *editor)
{
    *editor = (text_editor_t){.limit = TEXT_EDITOR_LIMIT, .morse = selected == INPUT_MORSE};
    reset_candidates(editor);
}

void text_editor_start_ascii(text_editor_t *editor, uint16_t limit)
{
    text_editor_start(editor);
    editor->limit = limit < TEXT_EDITOR_LIMIT ? limit : TEXT_EDITOR_LIMIT;
    editor->ascii_symbols = true;
}

bool text_editor_set(text_editor_t *editor, const char *value)
{
    size_t length = strnlen(value, sizeof(editor->text));
    if (length > editor->limit) {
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
    editor->code[0] = 0;
    editor->morse_notice = MORSE_OK;
    editor->mode_menu = editor->symbol_menu = false;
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
    return alphabet(editor) + editor->first;
}

uint8_t text_editor_left_count(const text_editor_t *editor)
{
    return (editor->count + 1) / 2;
}

bool text_editor_is_root(const text_editor_t *editor)
{
    return editor->count == candidate_count(editor);
}

static bool append(text_editor_t *editor, char value)
{
    reset_candidates(editor);
    if (editor->length >= editor->limit) {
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

const char *text_editor_mode_name(text_mode_t mode)
{
    static const char *const labels[] = {"Lowercase", "Uppercase", "Numbers and symbols"};
    return labels[mode];
}

void text_editor_set_mode(text_editor_t *editor, text_mode_t mode)
{
    editor->mode = mode;
    reset_candidates(editor);
}

static text_input_action_t morse_handle(text_editor_t *e, button_event_t event)
{
    bool tap = event == BUTTON_EVENT_LEFT_TAP || event == BUTTON_EVENT_RIGHT_TAP;
    bool hold = event == BUTTON_EVENT_LEFT_HOLD || event == BUTTON_EVENT_RIGHT_HOLD;
    if (!tap && !hold && event != BUTTON_EVENT_BOTH_TAP && event != BUTTON_EVENT_BOTH_HOLD)
        return TEXT_INPUT_KEEP;
    e->morse_notice = MORSE_OK;
    size_t n = strlen(e->code);
    if (e->mode_menu || e->symbol_menu) {
        unsigned count = e->symbol_menu ? sizeof text_ascii_symbols - 1 : MORSE_MENU_COUNT;
        if (tap) {
            e->mode_choice = (e->mode_choice + (event == BUTTON_EVENT_LEFT_TAP ? 1 : count - 1)) % count;
        } else if (!hold) {
            e->symbol_menu = e->mode_menu = false;
        } else if (e->symbol_menu) {
            e->symbol_menu = false;
            if (!append(e, text_ascii_symbols[e->mode_choice])) return TEXT_INPUT_FULL;
        } else {
            e->mode_menu = false;
            switch (e->mode_choice) {
            case MORSE_SUBMIT:
                if (!n) return TEXT_INPUT_FINISH;
                e->morse_notice = MORSE_PENDING;
                break;
            case MORSE_CONTINUE: break;
            case MORSE_CASE:
                text_editor_set_mode(e, e->mode == TEXT_UPPER ? TEXT_LOWER : TEXT_UPPER);
                break;
            case MORSE_SYMBOLS:
                if (n) e->morse_notice = MORSE_PENDING;
                else {
                    e->mode_choice = 0;
                    e->symbol_menu = true;
                }
                break;
            case MORSE_BACK: return TEXT_INPUT_BACK;
            }
        }
    } else if (tap) {
        if (n == MORSE_MAX) e->morse_notice = MORSE_TOO_LONG;
        else {
            e->code[n] = event == BUTTON_EVENT_LEFT_TAP ? '.' : '-';
            e->code[n+1] = 0;
        }
    } else if (event == BUTTON_EVENT_LEFT_HOLD) {
        char c = morse_decode(e->code, e->mode == TEXT_UPPER);
        if (!c) e->morse_notice = MORSE_INVALID;
        else if (!append(e, c)) return TEXT_INPUT_FULL;
        else e->code[0] = 0;
    } else if (event == BUTTON_EVENT_RIGHT_HOLD) {
        if (n) e->code[n-1] = 0;
        else text_editor_undo(e);
    } else if (event == BUTTON_EVENT_BOTH_TAP) {
        if (n) e->morse_notice = MORSE_PENDING;
        else if (!text_editor_space(e)) return TEXT_INPUT_FULL;
    } else {
        e->mode_choice = MORSE_SUBMIT;
        e->mode_menu = true;
    }
    return TEXT_INPUT_REDRAW;
}

text_input_action_t text_editor_handle(text_editor_t *editor, button_event_t event)
{
    if (editor->morse) return morse_handle(editor, event);
    if (editor->mode_menu) {
        if (event == BUTTON_EVENT_LEFT_TAP || event == BUTTON_EVENT_RIGHT_TAP) {
            editor->mode_choice = (editor->mode_choice + (event == BUTTON_EVENT_LEFT_TAP ? 1 : TEXT_MODE_COUNT - 1)) % TEXT_MODE_COUNT;
        } else if (event == BUTTON_EVENT_LEFT_HOLD || event == BUTTON_EVENT_RIGHT_HOLD) {
            text_editor_set_mode(editor, editor->mode_choice);
            editor->mode_menu = false;
        } else if (event == BUTTON_EVENT_BOTH_TAP) {
            editor->mode_menu = false;
        } else {
            return TEXT_INPUT_KEEP;
        }
        return TEXT_INPUT_REDRAW;
    }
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
        editor->can_finish_on_hold = false;
        editor->delete_on_release = false;
        return TEXT_INPUT_BACK;
    case BUTTON_EVENT_BOTH_HOLD:
        editor->can_finish_on_hold = false;
        editor->delete_on_release = false;
        editor->mode_choice = editor->mode;
        editor->mode_menu = true;
        return TEXT_INPUT_REDRAW;
    default:
        return TEXT_INPUT_KEEP;
    }
}
