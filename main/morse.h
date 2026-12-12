#pragma once
#include <stdbool.h>
#include <stddef.h>

enum { MORSE_MAX = 7 };
const char *morse_encode(char letter);
char morse_decode(const char *code, bool upper);
size_t morse_candidates(const char *prefix, bool upper, char *out, size_t capacity);
