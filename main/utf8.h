#pragma once

#include <stdint.h>

// Invalid sequences advance one byte and produce the replacement character.
uint32_t utf8_next(const char **text);
