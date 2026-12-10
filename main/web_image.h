#pragma once

#include <stddef.h>
#include <stdatomic.h>
#include <stdint.h>

enum { WEB_IMAGE_WIDTH = 224, WEB_IMAGE_HEIGHT = 80, WEB_IMAGE_INPUT_LIMIT = 32768 };
typedef enum { WEB_IMAGE_NONE, WEB_IMAGE_JPEG, WEB_IMAGE_PNG } web_image_format_t;

typedef struct {
    uint16_t *pixels;
    unsigned width;
    unsigned height;
} web_image_t;

const char *web_image_decode(web_image_t *image, web_image_format_t format, const uint8_t *data,
                             size_t length, const atomic_bool *cancelled);
