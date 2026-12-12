#include "morse.h"
#include <string.h>

// International Morse (ITU-R M.1677-1), plus common punctuation extensions.
static const struct { char letter; char code[MORSE_MAX + 1]; } alphabet[] = {
    {'A', ".-"}, {'B', "-..."}, {'C', "-.-."}, {'D', "-.."}, {'E', "."},
    {'F', "..-."}, {'G', "--."}, {'H', "...."}, {'I', ".."}, {'J', ".---"},
    {'K', "-.-"}, {'L', ".-.."}, {'M', "--"}, {'N', "-."}, {'O', "---"},
    {'P', ".--."}, {'Q', "--.-"}, {'R', ".-."}, {'S', "..."}, {'T', "-"},
    {'U', "..-"}, {'V', "...-"}, {'W', ".--"}, {'X', "-..-"}, {'Y', "-.--"}, {'Z', "--.."},
    {'0', "-----"}, {'1', ".----"}, {'2', "..---"}, {'3', "...--"}, {'4', "....-"},
    {'5', "....."}, {'6', "-...."}, {'7', "--..."}, {'8', "---.."}, {'9', "----."},
    {'.', ".-.-.-"}, {',', "--..--"}, {'?', "..--.."}, {'\'', ".----."}, {'!', "-.-.--"},
    {'/', "-..-."}, {'(', "-.--."}, {')', "-.--.-"}, {'&', ".-..."}, {':', "---..."},
    {';', "-.-.-."}, {'=', "-...-"}, {'+', ".-.-."}, {'-', "-....-"}, {'_', "..--.-"},
    {'"', ".-..-."}, {'$', "...-..-"}, {'@', ".--.-."},
};
enum { COUNT = sizeof alphabet / sizeof alphabet[0] };

static char letter_at(unsigned i, bool upper)
{
    char c = alphabet[i].letter;
    return !upper && c >= 'A' && c <= 'Z' ? c + ('a' - 'A') : c;
}

const char *morse_encode(char letter)
{
    if (letter >= 'a' && letter <= 'z') letter -= 'a' - 'A';
    for (unsigned i = 0; i < COUNT; ++i)
        if (alphabet[i].letter == letter) return alphabet[i].code;
    return NULL;
}

char morse_decode(const char *code, bool upper)
{
    for (unsigned i = 0; i < COUNT; ++i)
        if (!strcmp(alphabet[i].code, code)) return letter_at(i, upper);
    return 0;
}

size_t morse_candidates(const char *prefix, bool upper, char *out, size_t capacity)
{
    size_t n = 0, len = strlen(prefix);
    for (unsigned i = 0; i < COUNT; ++i) {
        if (strncmp(alphabet[i].code, prefix, len)) continue;
        if (n + 1 < capacity) out[n] = letter_at(i, upper);
        n++;
    }
    if (capacity) out[n < capacity ? n : capacity - 1] = 0;
    return n;
}
