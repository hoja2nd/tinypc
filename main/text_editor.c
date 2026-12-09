#include "text_editor.h"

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
        editor->text[--editor->length] = '\0';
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
