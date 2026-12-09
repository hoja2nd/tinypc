#include "utf8.h"

uint32_t utf8_next(const char **text)
{
    const unsigned char *bytes = (const unsigned char *)*text;
    uint32_t value = bytes[0];
    if (value == 0) {
        return 0;
    }
    ++*text;
    if (value < 0x80) {
        return value;
    }

    unsigned length;
    uint32_t minimum;
    if (value >= 0xC2 && value <= 0xDF) {
        value &= 0x1F;
        length = 2;
        minimum = 0x80;
    } else if (value >= 0xE0 && value <= 0xEF) {
        value &= 0x0F;
        length = 3;
        minimum = 0x800;
    } else if (value >= 0xF0 && value <= 0xF4) {
        value &= 0x07;
        length = 4;
        minimum = 0x10000;
    } else {
        return 0xFFFD;
    }

    for (unsigned index = 1; index < length; ++index) {
        if ((bytes[index] & 0xC0) != 0x80) {
            return 0xFFFD;
        }
        value = (value << 6) | (bytes[index] & 0x3F);
    }
    if (value < minimum || value > 0x10FFFF || (value >= 0xD800 && value <= 0xDFFF)) {
        return 0xFFFD;
    }
    *text += length - 1;
    return value;
}
