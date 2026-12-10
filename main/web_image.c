#include "web_image.h"

#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include "esp32/rom/tjpgd.h"
#include "miniz.h"

enum { PNG_DIMENSION_LIMIT = 1024, JPEG_DIMENSION_LIMIT = 2048, JPEG_WORK_BYTES = 6144 };

static bool allocate_image(web_image_t *image, unsigned width, unsigned height)
{
    unsigned tw = width;
    unsigned th = height;
    if (tw > WEB_IMAGE_WIDTH) {
        tw = WEB_IMAGE_WIDTH;
        th = height * tw / width;
    }
    if (th > WEB_IMAGE_HEIGHT) {
        th = WEB_IMAGE_HEIGHT;
        tw = width * th / height;
    }
    image->width = tw ? tw : 1;
    image->height = th ? th : 1;
    image->pixels = calloc(image->width * image->height, sizeof(*image->pixels));
    return image->pixels != NULL;
}

static uint16_t rgb565(unsigned red, unsigned green, unsigned blue)
{
    return ((red & 0xf8) << 8) | ((green & 0xfc) << 3) | (blue >> 3);
}

typedef struct {
    const uint8_t *data;
    size_t left;
    web_image_t *image;
    unsigned width;
    unsigned height;
    const atomic_bool *cancelled;
} jpeg_t;

static UINT jpeg_input(JDEC *decoder, BYTE *dest, UINT length)
{
    jpeg_t *jpeg = decoder->device;
    if (atomic_load(jpeg->cancelled)) {
        return 0;
    }
    if (length > jpeg->left) {
        length = jpeg->left;
    }
    if (dest) {
        memcpy(dest, jpeg->data, length);
    }
    jpeg->left -= length;
    jpeg->data += length;
    return length;
}

static UINT jpeg_output(JDEC *decoder, void *data, JRECT *area)
{
    jpeg_t *jpeg = decoder->device;
    if (atomic_load(jpeg->cancelled)) {
        return 0;
    }
    web_image_t *image = jpeg->image;
    unsigned start_x = (area->left * image->width + jpeg->width - 1) / jpeg->width;
    unsigned start_y = (area->top * image->height + jpeg->height - 1) / jpeg->height;
    unsigned columns = area->right - area->left + 1;
    for (unsigned y = start_y; y < image->height; ++y) {
        unsigned sy = y * jpeg->height / image->height;
        if (sy > area->bottom) {
            break;
        }
        for (unsigned x = start_x; x < image->width; ++x) {
            unsigned sx = x * jpeg->width / image->width;
            if (sx > area->right) {
                break;
            }
            const uint8_t *p = (const uint8_t *)data + 3 * ((sy - area->top) * columns + sx - area->left);
            image->pixels[y * image->width + x] = rgb565(p[0], p[1], p[2]);
        }
    }
    return 1;
}

static const char *decode_jpeg(web_image_t *image, const uint8_t *bytes, size_t size, const atomic_bool *cancelled)
{
    void *work = malloc(JPEG_WORK_BYTES);
    if (!work) {
        return "Out of memory for JPEG";
    }
    jpeg_t jpeg = {.data = bytes, .left = size, .image = image, .cancelled = cancelled};
    JDEC decoder = {0};
    const char *error = "JPEG is invalid or unsupported";
    if (jd_prepare(&decoder, jpeg_input, work, JPEG_WORK_BYTES, &jpeg) == JDR_OK && decoder.width && decoder.height) {
        if (decoder.width > JPEG_DIMENSION_LIMIT || decoder.height > JPEG_DIMENSION_LIMIT) {
            error = "JPEG dimensions exceed limit";
        } else {
            unsigned scale = 0;
            while (scale < 3 && (decoder.width >> (scale + 1)) && (decoder.height >> (scale + 1)) &&
                   ((decoder.width >> scale) > WEB_IMAGE_WIDTH || (decoder.height >> scale) > WEB_IMAGE_HEIGHT)) {
                ++scale;
            }
            jpeg.width = decoder.width >> scale;
            jpeg.height = decoder.height >> scale;
            if (!allocate_image(image, decoder.width, decoder.height)) {
                error = "Out of memory for JPEG";
            } else if (jd_decomp(&decoder, jpeg_output, scale) == JDR_OK) {
                error = NULL;
            }
        }
    }
    free(work);
    return error;
}

static uint32_t be32(const uint8_t *bytes)
{
    return (uint32_t)bytes[0] << 24 | (uint32_t)bytes[1] << 16 | (uint32_t)bytes[2] << 8 | bytes[3];
}

typedef struct {
    web_image_t *image;
    const uint8_t *palette;
    const uint8_t *alpha;
    unsigned colors;
    unsigned alphas;
    unsigned width;
    unsigned height;
    unsigned channels;
    unsigned color_type;
    unsigned src_y;
    unsigned dst_y;
    unsigned offset;
    int filter;
    uint8_t *row;
    uint8_t *previous;
} png_t;

static unsigned paeth(unsigned left, unsigned up, unsigned corner)
{
    int prediction = (int)left + (int)up - (int)corner;
    int a = abs(prediction - (int)left);
    int b = abs(prediction - (int)up);
    int c = abs(prediction - (int)corner);
    return a <= b && a <= c ? left : b <= c ? up : corner;
}

static unsigned filter_byte(const png_t *png)
{
    unsigned offset = png->offset;
    unsigned left = offset >= png->channels ? png->row[offset - png->channels] : 0;
    unsigned up = png->previous[offset];
    unsigned corner = offset >= png->channels ? png->previous[offset - png->channels] : 0;
    switch (png->filter) {
    case 1: return left;
    case 2: return up;
    case 3: return (left + up) / 2;
    case 4: return paeth(left, up, corner);
    default: return 0;
    }
}

static bool png_output_row(png_t *png)
{
    web_image_t *image = png->image;
    if (png->dst_y == image->height || png->src_y != png->dst_y * png->height / image->height) {
        return true;
    }
    unsigned dest = png->dst_y++ * image->width;
    for (unsigned x = 0; x < image->width; ++x) {
        const uint8_t *p = png->row + x * png->width / image->width * png->channels;
        unsigned alpha = 255;
        unsigned red = p[0], green = p[0], blue = p[0];
        if (png->color_type == 3) {
            if (p[0] >= png->colors) {
                return false;
            }
            alpha = p[0] < png->alphas ? png->alpha[p[0]] : 255;
            const uint8_t *color = png->palette + 3 * p[0];
            red = color[0];
            green = color[1];
            blue = color[2];
        } else if (png->channels >= 3) {
            green = p[1];
            blue = p[2];
        }
        if (png->color_type == 4 || png->color_type == 6) {
            alpha = p[png->channels - 1];
        }
        image->pixels[dest + x] = rgb565((red * alpha + 16 * (255 - alpha)) / 255,
                                        (green * alpha + 16 * (255 - alpha)) / 255,
                                        (blue * alpha + 24 * (255 - alpha)) / 255);
    }
    return true;
}

static bool png_output(png_t *png, const uint8_t *data, size_t size)
{
    for (size_t index = 0; index < size; ++index) {
        if (png->src_y == png->height) {
            return false;
        }
        uint8_t byte = data[index];
        if (png->filter < 0) {
            if (byte > 4) {
                return false;
            }
            png->filter = byte;
            continue;
        }
        png->row[png->offset] = byte + filter_byte(png);
        if (++png->offset == png->width * png->channels) {
            if (!png_output_row(png)) {
                return false;
            }
            uint8_t *swap = png->row;
            png->row = png->previous;
            png->previous = swap;
            png->filter = -1;
            png->offset = 0;
            ++png->src_y;
        }
    }
    return true;
}

static bool png_header(const uint8_t *data, size_t length, png_t *png)
{
    static const uint8_t signature[] = {137, 'P', 'N', 'G', 13, 10, 26, 10};
    static const uint8_t channels[] = {1, 0, 3, 1, 2, 0, 4};
    if (length < 33 || memcmp(data, signature, sizeof(signature)) || be32(data + 8) != 13 ||
        memcmp(data + 12, "IHDR", 4) || mz_crc32(0, data + 12, 17) != be32(data + 29)) {
        return false;
    }
    png->width = be32(data + 16);
    png->height = be32(data + 20);
    png->color_type = data[25];
    if (png->color_type >= sizeof(channels)) {
        return false;
    }
    png->channels = channels[png->color_type];
    return png->channels && png->width && png->height && png->width <= PNG_DIMENSION_LIMIT &&
           png->height <= PNG_DIMENSION_LIMIT && data[24] == 8 && !data[26] && !data[27] && !data[28];
}

static bool png_stream(png_t *png, tinfl_decompressor *inflate, uint8_t *dictionary, const uint8_t *data,
                       size_t size, const atomic_bool *cancelled)
{
    tinfl_init(inflate);
    size_t output = 0;
    tinfl_status status = TINFL_STATUS_NEEDS_MORE_INPUT;
    unsigned idat = 0;
    while (size >= 12 && !atomic_load(cancelled)) {
        size_t count = be32(data);
        if (count > size - 12 || mz_crc32(0, data + 4, count + 4) != be32(data + 8 + count)) {
            return false;
        }
        const uint8_t *chunk = data + 8;
        const uint8_t *next = chunk + count + 4;
        if (memcmp(data + 4, "IDAT", 4) == 0) {
            if (idat == 2 || (png->color_type == 3 && !png->colors)) {
                return false;
            }
            idat = 1;
            unsigned flags = TINFL_FLAG_PARSE_ZLIB_HEADER;
            if (size - (count + 12) >= 12 && memcmp(next + 4, "IDAT", 4) == 0) {
                flags |= TINFL_FLAG_HAS_MORE_INPUT;
            }
            size_t offset = 0;
            do {
                size_t available = count - offset;
                size_t produced = TINFL_LZ_DICT_SIZE - output;
                status = tinfl_decompress(inflate, chunk + offset, &available, dictionary, dictionary + output, &produced, flags);
                if (status < 0 || !png_output(png, dictionary + output, produced)) {
                    return false;
                }
                offset += available;
                output = (output + produced) % TINFL_LZ_DICT_SIZE;
            } while (status == TINFL_STATUS_HAS_MORE_OUTPUT && !atomic_load(cancelled));
            if (offset != count) {
                return false;
            }
        } else if (!memcmp(data + 4, "IEND", 4)) {
            return count == 0 && status == TINFL_STATUS_DONE && png->src_y == png->height;
        } else {
            if (!idat && !memcmp(data + 4, "PLTE", 4) && count && count <= 768 && !(count % 3)) {
                png->colors = count / 3;
                png->palette = chunk;
            } else if (!idat && !memcmp(data + 4, "tRNS", 4) && count <= png->colors) {
                png->alphas = count;
                png->alpha = chunk;
            } else if (idat) {
                idat = 2;
            }
        }
        data = next;
        size -= count + 12;
    }
    return false;
}

static const char *decode_png(web_image_t *image, const uint8_t *bytes, size_t size, const atomic_bool *cancelled)
{
    png_t png = {.image = image, .filter = -1};
    if (!png_header(bytes, size, &png)) {
        return "PNG format or dimensions unsupported";
    }
    size_t stride = png.width * png.channels;
    uint8_t *buffers = calloc(1, TINFL_LZ_DICT_SIZE + 2 * stride);
    tinfl_decompressor *inflate = malloc(sizeof(*inflate));
    const char *error = "Out of memory for PNG";
    if (buffers && inflate && allocate_image(image, png.width, png.height)) {
        png.row = buffers + TINFL_LZ_DICT_SIZE;
        png.previous = png.row + stride;
        error = png_stream(&png, inflate, buffers, bytes + 33, size - 33, cancelled) ? NULL : "Invalid PNG data";
    }
    free(inflate);
    free(buffers);
    return error;
}

const char *web_image_decode(web_image_t *image, web_image_format_t format, const uint8_t *bytes,
                             size_t length, const atomic_bool *cancelled)
{
    if (length == 0 || length > WEB_IMAGE_INPUT_LIMIT) {
        return "Image size limit";
    }
    const char *error = format == WEB_IMAGE_JPEG ? decode_jpeg(image, bytes, length, cancelled) :
                        decode_png(image, bytes, length, cancelled);
    if (error) {
        free(image->pixels);
        *image = (web_image_t){0};
    }
    return error;
}
