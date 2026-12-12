#include "display.h"

#include <string.h>
#include "board.h"
#include "driver/gpio.h"
#include "driver/ledc.h"
#include "driver/spi_master.h"
#include "esp_attr.h"
#include "esp_check.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_panel_vendor.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "utf8.h"

enum { STRIP_ROWS = 8, GLYPH_WIDTH = 6, BACKLIGHT_MAX_DUTY = 1023 };

static const char *TAG = "display";
static esp_lcd_panel_handle_t panel;
static StaticSemaphore_t transfer_storage;
static SemaphoreHandle_t transferred;
static DMA_ATTR uint16_t pixels[BOARD_LCD_WIDTH * STRIP_ROWS];

static bool color_transferred(esp_lcd_panel_io_handle_t io,
                              esp_lcd_panel_io_event_data_t *event, void *context)
{
    BaseType_t wake = pdFALSE;
    xSemaphoreGiveFromISR((SemaphoreHandle_t)context, &wake);
    return wake == pdTRUE;
}

static esp_err_t draw_strip(int x, int y, int width, int height)
{
    ESP_RETURN_ON_ERROR(esp_lcd_panel_draw_bitmap(panel, x, y, x + width, y + height, pixels),
                        TAG, "write pixels");
    // The SPI driver reads the strip asynchronously. Keep it until DMA is done.
    xSemaphoreTake(transferred, portMAX_DELAY);
    return ESP_OK;
}

esp_err_t display_init(void)
{
    const gpio_config_t backlight = {
        .pin_bit_mask = 1ULL << BOARD_LCD_BACKLIGHT,
        .mode = GPIO_MODE_OUTPUT,
    };
    ESP_RETURN_ON_ERROR(gpio_config(&backlight), TAG, "backlight GPIO");
    ESP_RETURN_ON_ERROR(gpio_set_level(BOARD_LCD_BACKLIGHT, 0), TAG, "backlight off");
    ESP_RETURN_ON_ERROR(gpio_hold_dis(BOARD_LCD_BACKLIGHT), TAG, "release backlight hold");
    gpio_deep_sleep_hold_dis();

    const spi_bus_config_t bus = {
        .mosi_io_num = BOARD_LCD_MOSI,
        .miso_io_num = -1,
        .sclk_io_num = BOARD_LCD_SCLK,
        .quadwp_io_num = -1,
        .quadhd_io_num = -1,
        .max_transfer_sz = sizeof(pixels),
    };
    ESP_RETURN_ON_ERROR(spi_bus_initialize(SPI3_HOST, &bus, SPI_DMA_CH_AUTO), TAG, "SPI bus");
    transferred = xSemaphoreCreateBinaryStatic(&transfer_storage);
    const esp_lcd_panel_io_spi_config_t io_config = {
        .cs_gpio_num = BOARD_LCD_CS,
        .dc_gpio_num = BOARD_LCD_DC,
#ifdef CONFIG_TINYPC_DOOM
        .pclk_hz = 40000000,
#else
        .pclk_hz = 20000000,
#endif
        .lcd_cmd_bits = 8,
        .lcd_param_bits = 8,
        .trans_queue_depth = 1,
        .on_color_trans_done = color_transferred,
        .user_ctx = transferred,
    };
    esp_lcd_panel_io_handle_t io;
    ESP_RETURN_ON_ERROR(esp_lcd_new_panel_io_spi(SPI3_HOST, &io_config, &io), TAG, "SPI panel IO");
    const esp_lcd_panel_dev_config_t panel_config = {
        .reset_gpio_num = BOARD_LCD_RESET,
        .rgb_ele_order = LCD_RGB_ELEMENT_ORDER_RGB,
        .data_endian = LCD_RGB_DATA_ENDIAN_BIG,
        .bits_per_pixel = 16,
    };
    ESP_RETURN_ON_ERROR(esp_lcd_new_panel_st7789(io, &panel_config, &panel), TAG, "ST7789 driver");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_reset(panel), TAG, "panel reset");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_init(panel), TAG, "panel init");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_swap_xy(panel, true), TAG, "swap axes");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_mirror(panel, true, false), TAG, "landscape rotation");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_set_gap(panel, BOARD_LCD_X_GAP, BOARD_LCD_Y_GAP), TAG, "panel gap");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_invert_color(panel, true), TAG, "panel inversion");
    ESP_RETURN_ON_ERROR(display_fill(0, 0, BOARD_LCD_WIDTH, BOARD_LCD_HEIGHT, 0), TAG, "clear panel");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_disp_on_off(panel, true), TAG, "display on");

    const ledc_timer_config_t timer = {
        .speed_mode = LEDC_LOW_SPEED_MODE,
        .duty_resolution = LEDC_TIMER_10_BIT,
        .timer_num = LEDC_TIMER_0,
        .freq_hz = 5000,
        .clk_cfg = LEDC_AUTO_CLK,
    };
    ESP_RETURN_ON_ERROR(ledc_timer_config(&timer), TAG, "backlight timer");
    const ledc_channel_config_t channel = {
        .gpio_num = BOARD_LCD_BACKLIGHT,
        .speed_mode = LEDC_LOW_SPEED_MODE,
        .channel = LEDC_CHANNEL_0,
        .timer_sel = LEDC_TIMER_0,
        .duty = 0,
    };
    return ledc_channel_config(&channel);
}

esp_err_t display_set_brightness(uint8_t percent)
{
    if (percent > 100) {
        return ESP_ERR_INVALID_ARG;
    }
    uint32_t duty = ((uint32_t)percent * BACKLIGHT_MAX_DUTY + 50) / 100;
    ESP_RETURN_ON_ERROR(ledc_set_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0, duty), TAG, "set backlight duty");
    return ledc_update_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0);
}

esp_err_t display_set_sleep(bool sleep, uint8_t brightness)
{
    if (sleep) {
        ESP_RETURN_ON_ERROR(display_set_brightness(0), TAG, "backlight off");
        ESP_RETURN_ON_ERROR(esp_lcd_panel_disp_on_off(panel, false), TAG, "display off");
        return esp_lcd_panel_disp_sleep(panel, true);
    }
    ESP_RETURN_ON_ERROR(esp_lcd_panel_disp_sleep(panel, false), TAG, "wake panel");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_disp_on_off(panel, true), TAG, "display on");
    return display_set_brightness(brightness);
}

esp_err_t display_hold_backlight_off(void)
{
    ESP_RETURN_ON_ERROR(ledc_stop(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0, 0), TAG, "stop backlight PWM");
    ESP_RETURN_ON_ERROR(gpio_hold_en(BOARD_LCD_BACKLIGHT), TAG, "hold backlight off");
    gpio_deep_sleep_hold_en();
    return ESP_OK;
}

esp_err_t display_fill(int x, int y, int width, int height, uint16_t color)
{
    if (x < 0 || x >= BOARD_LCD_WIDTH || y < 0 || y >= BOARD_LCD_HEIGHT ||
        width <= 0 || width > BOARD_LCD_WIDTH - x || height <= 0 || height > BOARD_LCD_HEIGHT - y) {
        return ESP_ERR_INVALID_ARG;
    }
    uint16_t wire_color = __builtin_bswap16(color);
    for (int i = 0; i < width * STRIP_ROWS; ++i) {
        pixels[i] = wire_color;
    }
    for (int row = 0; row < height; row += STRIP_ROWS) {
        int rows = height - row < STRIP_ROWS ? height - row : STRIP_ROWS;
        ESP_RETURN_ON_ERROR(draw_strip(x, y + row, width, rows), TAG, "fill strip");
    }
    return ESP_OK;
}

typedef struct {
    int x;
    int y;
    int width;
    int height;
    int left;
    int top;
} clipped_image_t;

static clipped_image_t clip_image(int x, int y, int width, int height)
{
    int64_t end_x = (int64_t)x + width;
    int64_t end_y = (int64_t)y + height;
    if (end_x <= 0 || end_y <= 0 || x >= BOARD_LCD_WIDTH || y >= BOARD_LCD_HEIGHT) {
        return (clipped_image_t){0};
    }
    int visible_x = x < 0 ? 0 : x;
    int visible_y = y < 0 ? 0 : y;
    return (clipped_image_t){
        .x = visible_x, .y = visible_y,
        .width = (end_x > BOARD_LCD_WIDTH ? BOARD_LCD_WIDTH : end_x) - visible_x,
        .height = (end_y > BOARD_LCD_HEIGHT ? BOARD_LCD_HEIGHT : end_y) - visible_y,
        .left = visible_x - x, .top = visible_y - y,
    };
}

static bool valid_image(int width, int height, const void *data, size_t pixel_bytes)
{
    return data && width > 0 && height > 0 && (size_t)width <= SIZE_MAX / (size_t)height / pixel_bytes;
}

esp_err_t display_image(int x, int y, int width, int height, const uint16_t *rgb565)
{
    if (!valid_image(width, height, rgb565, sizeof(*rgb565))) {
        return ESP_ERR_INVALID_ARG;
    }
    clipped_image_t clip = clip_image(x, y, width, height);
    for (int top = 0; top < clip.height; top += STRIP_ROWS) {
        int rows = clip.height - top < STRIP_ROWS ? clip.height - top : STRIP_ROWS;
        for (int row = 0; row < rows; ++row) {
            const uint16_t *source = rgb565 + (size_t)(clip.top + top + row) * width + clip.left;
            for (int col = 0; col < clip.width; ++col) {
                pixels[row * clip.width + col] = __builtin_bswap16(source[col]);
            }
        }
        ESP_RETURN_ON_ERROR(draw_strip(clip.x, clip.y + top, clip.width, rows), TAG, "image strip");
    }
    return ESP_OK;
}

esp_err_t display_draw_rows(int x, int y, int width, int height, display_row_fn render, void *context)
{
    if (!render || width <= 0 || height <= 0) {
        return ESP_ERR_INVALID_ARG;
    }
    clipped_image_t clip = clip_image(x, y, width, height);
    for (int top = 0; top < clip.height; top += STRIP_ROWS) {
        int rows = clip.height - top < STRIP_ROWS ? clip.height - top : STRIP_ROWS;
        for (int row = 0; row < rows; ++row) {
            uint16_t *target = pixels + row * clip.width;
            render(context, clip.x, clip.y + top + row, clip.width, target);
            for (int col = 0; col < clip.width; ++col) {
                target[col] = __builtin_bswap16(target[col]);
            }
        }
        ESP_RETURN_ON_ERROR(draw_strip(clip.x, clip.y + top, clip.width, rows), TAG, "generated strip");
    }
    return ESP_OK;
}

esp_err_t display_sprite(int x, int y, int width, int height, const uint16_t *rgb565, uint16_t transparent)
{
    if (!valid_image(width, height, rgb565, sizeof(*rgb565))) {
        return ESP_ERR_INVALID_ARG;
    }
    clipped_image_t clip = clip_image(x, y, width, height);
    for (int row = 0; row < clip.height; ++row) {
        const uint16_t *source = rgb565 + (size_t)(clip.top + row) * width + clip.left;
        int col = 0;
        while (col < clip.width) {
            if (source[col] == transparent) {
                ++col;
                continue;
            }
            int start = col;
            do {
                pixels[col - start] = __builtin_bswap16(source[col]);
                ++col;
            } while (col < clip.width && source[col] != transparent);
            ESP_RETURN_ON_ERROR(draw_strip(clip.x + start, clip.y + row, col - start, 1), TAG, "sprite span");
        }
    }
    return ESP_OK;
}

esp_err_t display_bitmap(int x, int y, int width, int height, const uint8_t *bits,
                         uint16_t color, uint16_t background)
{
    if (!valid_image(width, height, bits, 1)) {
        return ESP_ERR_INVALID_ARG;
    }
    clipped_image_t clip = clip_image(x, y, width, height);
    size_t stride = ((size_t)width + 7) / 8;
    uint16_t ink = __builtin_bswap16(color);
    uint16_t paper = __builtin_bswap16(background);
    for (int top = 0; top < clip.height; top += STRIP_ROWS) {
        int rows = clip.height - top < STRIP_ROWS ? clip.height - top : STRIP_ROWS;
        for (int row = 0; row < rows; ++row) {
            const uint8_t *source = bits + (size_t)(clip.top + top + row) * stride;
            for (int col = 0; col < clip.width; ++col) {
                int bit = clip.left + col;
                pixels[row * clip.width + col] = source[bit / 8] & (0x80 >> (bit % 8)) ? ink : paper;
            }
        }
        ESP_RETURN_ON_ERROR(draw_strip(clip.x, clip.y + top, clip.width, rows), TAG, "bitmap strip");
    }
    return ESP_OK;
}

// Five column glyphs with bit zero at the top. Text cells include a blank column and row.
static const uint8_t glyphs[128][5] = {
    ['!'] = {0x00, 0x00, 0x5f, 0x00, 0x00},
    ['"'] = {0x00, 0x07, 0x00, 0x07, 0x00},
    ['#'] = {0x14, 0x7f, 0x14, 0x7f, 0x14},
    ['$'] = {0x24, 0x2a, 0x7f, 0x2a, 0x12},
    ['%'] = {0x63, 0x13, 0x08, 0x64, 0x63},
    ['&'] = {0x36, 0x49, 0x55, 0x22, 0x50},
    ['\''] = {0x00, 0x00, 0x03, 0x00, 0x00},
    ['('] = {0x00, 0x1c, 0x22, 0x41, 0x00},
    [')'] = {0x00, 0x41, 0x22, 0x1c, 0x00},
    ['*'] = {0x14, 0x08, 0x3e, 0x08, 0x14},
    ['+'] = {0x08, 0x08, 0x3e, 0x08, 0x08},
    [','] = {0x00, 0x50, 0x30, 0x00, 0x00},
    ['-'] = {0x08, 0x08, 0x08, 0x08, 0x08},
    ['.'] = {0x00, 0x60, 0x60, 0x00, 0x00},
    ['/'] = {0x60, 0x18, 0x04, 0x02, 0x01},
    [':'] = {0x00, 0x36, 0x36, 0x00, 0x00},
    [';'] = {0x00, 0x56, 0x36, 0x00, 0x00},
    ['<'] = {0x08, 0x14, 0x22, 0x41, 0x00},
    ['='] = {0x14, 0x14, 0x14, 0x14, 0x14},
    ['>'] = {0x00, 0x41, 0x22, 0x14, 0x08},
    ['?'] = {0x02, 0x01, 0x51, 0x09, 0x06},
    ['@'] = {0x3e, 0x41, 0x5d, 0x55, 0x1e},
    ['['] = {0x00, 0x7f, 0x41, 0x41, 0x00},
    ['\\'] = {0x01, 0x02, 0x0c, 0x10, 0x60},
    [']'] = {0x00, 0x41, 0x41, 0x7f, 0x00},
    ['^'] = {0x04, 0x02, 0x01, 0x02, 0x04},
    ['_'] = {0x40, 0x40, 0x40, 0x40, 0x40},
    ['`'] = {0x00, 0x01, 0x02, 0x00, 0x00},
    ['{'] = {0x08, 0x08, 0x36, 0x41, 0x00},
    ['|'] = {0x00, 0x00, 0x7f, 0x00, 0x00},
    ['}'] = {0x00, 0x41, 0x36, 0x08, 0x08},
    ['~'] = {0x02, 0x01, 0x02, 0x04, 0x02},
    ['0'] = {0x3e, 0x51, 0x49, 0x45, 0x3e},
    ['1'] = {0x00, 0x42, 0x7f, 0x40, 0x00},
    ['2'] = {0x62, 0x51, 0x49, 0x49, 0x46},
    ['3'] = {0x22, 0x41, 0x49, 0x49, 0x36},
    ['4'] = {0x18, 0x14, 0x12, 0x7f, 0x10},
    ['5'] = {0x2f, 0x49, 0x49, 0x49, 0x31},
    ['6'] = {0x3e, 0x49, 0x49, 0x49, 0x32},
    ['7'] = {0x01, 0x71, 0x09, 0x05, 0x03},
    ['8'] = {0x36, 0x49, 0x49, 0x49, 0x36},
    ['9'] = {0x26, 0x49, 0x49, 0x49, 0x3e},
    ['A'] = {0x7e, 0x09, 0x09, 0x09, 0x7e},
    ['B'] = {0x7f, 0x49, 0x49, 0x49, 0x36},
    ['C'] = {0x3e, 0x41, 0x41, 0x41, 0x22},
    ['D'] = {0x7f, 0x41, 0x41, 0x22, 0x1c},
    ['E'] = {0x7f, 0x49, 0x49, 0x49, 0x41},
    ['F'] = {0x7f, 0x09, 0x09, 0x09, 0x01},
    ['G'] = {0x3e, 0x41, 0x49, 0x49, 0x3a},
    ['H'] = {0x7f, 0x08, 0x08, 0x08, 0x7f},
    ['I'] = {0x00, 0x41, 0x7f, 0x41, 0x00},
    ['J'] = {0x20, 0x40, 0x41, 0x3f, 0x01},
    ['K'] = {0x7f, 0x08, 0x14, 0x22, 0x41},
    ['L'] = {0x7f, 0x40, 0x40, 0x40, 0x40},
    ['M'] = {0x7f, 0x02, 0x0c, 0x02, 0x7f},
    ['N'] = {0x7f, 0x06, 0x08, 0x30, 0x7f},
    ['O'] = {0x3e, 0x41, 0x41, 0x41, 0x3e},
    ['P'] = {0x7f, 0x09, 0x09, 0x09, 0x06},
    ['Q'] = {0x3e, 0x41, 0x51, 0x21, 0x5e},
    ['R'] = {0x7f, 0x09, 0x19, 0x29, 0x46},
    ['S'] = {0x46, 0x49, 0x49, 0x49, 0x31},
    ['T'] = {0x01, 0x01, 0x7f, 0x01, 0x01},
    ['U'] = {0x3f, 0x40, 0x40, 0x40, 0x3f},
    ['V'] = {0x1f, 0x20, 0x40, 0x20, 0x1f},
    ['W'] = {0x3f, 0x40, 0x38, 0x40, 0x3f},
    ['X'] = {0x63, 0x14, 0x08, 0x14, 0x63},
    ['Y'] = {0x07, 0x08, 0x70, 0x08, 0x07},
    ['Z'] = {0x61, 0x51, 0x49, 0x45, 0x43},
    ['a'] = {0x20, 0x54, 0x54, 0x54, 0x78},
    ['b'] = {0x7f, 0x48, 0x44, 0x44, 0x38},
    ['c'] = {0x38, 0x44, 0x44, 0x44, 0x28},
    ['d'] = {0x38, 0x44, 0x44, 0x48, 0x7f},
    ['e'] = {0x38, 0x54, 0x54, 0x54, 0x18},
    ['f'] = {0x08, 0x7e, 0x09, 0x01, 0x02},
    ['g'] = {0x0c, 0x52, 0x52, 0x52, 0x3e},
    ['h'] = {0x7f, 0x08, 0x04, 0x04, 0x78},
    ['i'] = {0x00, 0x44, 0x7d, 0x40, 0x00},
    ['j'] = {0x20, 0x40, 0x44, 0x3d, 0x00},
    ['k'] = {0x7f, 0x10, 0x28, 0x44, 0x00},
    ['l'] = {0x00, 0x41, 0x7f, 0x40, 0x00},
    ['m'] = {0x7c, 0x04, 0x18, 0x04, 0x78},
    ['n'] = {0x7c, 0x08, 0x04, 0x04, 0x78},
    ['o'] = {0x38, 0x44, 0x44, 0x44, 0x38},
    ['p'] = {0x7c, 0x14, 0x14, 0x14, 0x08},
    ['q'] = {0x08, 0x14, 0x14, 0x18, 0x7c},
    ['r'] = {0x7c, 0x08, 0x04, 0x04, 0x08},
    ['s'] = {0x48, 0x54, 0x54, 0x54, 0x24},
    ['t'] = {0x04, 0x3f, 0x44, 0x40, 0x20},
    ['u'] = {0x3c, 0x40, 0x40, 0x20, 0x7c},
    ['v'] = {0x1c, 0x20, 0x40, 0x20, 0x1c},
    ['w'] = {0x3c, 0x40, 0x30, 0x40, 0x3c},
    ['x'] = {0x44, 0x28, 0x10, 0x28, 0x44},
    ['y'] = {0x0c, 0x50, 0x50, 0x50, 0x3c},
    ['z'] = {0x44, 0x64, 0x54, 0x4c, 0x44},
};

esp_err_t display_text_scaled(int x, int y, const char *text, unsigned scale,
                              uint16_t color, uint16_t background)
{
    if (scale < 1 || scale > 2 || x < 0 || x >= BOARD_LCD_WIDTH ||
        y < 0 || y > BOARD_LCD_HEIGHT - (int)scale * STRIP_ROWS) {
        return ESP_ERR_INVALID_ARG;
    }
    int cell_width = GLYPH_WIDTH * (int)scale;
    int count = (int)strnlen(text, (BOARD_LCD_WIDTH - x) / cell_width);
    if (count == 0) {
        return ESP_OK;
    }
    int width = count * cell_width;
    uint16_t ink = __builtin_bswap16(color);
    uint16_t paper = __builtin_bswap16(background);
    for (unsigned strip = 0; strip < scale; ++strip) {
        for (int cell = 0; cell < count; ++cell) {
            unsigned ch = (unsigned char)text[cell];
            const uint8_t *glyph = glyphs[ch < 128 ? ch : '?'];
            for (int row = 0; row < STRIP_ROWS; ++row) {
                unsigned glyph_row = (strip * STRIP_ROWS + row) / scale;
                for (int col = 0; col < cell_width; ++col) {
                    unsigned glyph_col = col / scale;
                    bool set = glyph_col < 5 && ((glyph[glyph_col] >> glyph_row) & 1);
                    pixels[row * width + cell * cell_width + col] = set ? ink : paper;
                }
            }
        }
        ESP_RETURN_ON_ERROR(draw_strip(x, y + strip * STRIP_ROWS, width, STRIP_ROWS), TAG, "text strip");
    }
    return ESP_OK;
}

esp_err_t display_text(int x, int y, const char *text, uint16_t color, uint16_t background)
{
    return display_text_scaled(x, y, text, 1, color, background);
}

extern const uint8_t hangul_font[] asm("_binary_tiny_hangul_font_start");

static unsigned collect_line(const char **text, int width, int ascii_width, uint32_t *codepoints)
{
    unsigned count = 0;
    int used_width = 0;
    while (**text) {
        const char *end = *text;
        uint32_t codepoint = utf8_next(&end);
        if (codepoint == '\n') {
            *text = end;
            break;
        }
        int cell_width = codepoint >= 0xAC00 && codepoint <= 0xD7A3 ? 16 : ascii_width;
        if (used_width + cell_width > width) {
            break;
        }
        if (codepoints) {
            codepoints[count] = codepoint;
        }
        ++count;
        used_width += cell_width;
        *text = end;
    }
    return count;
}

const char *display_utf8_next_line(const char *text, int width)
{
    if (text && width >= 16) {
        collect_line(&text, width, GLYPH_WIDTH, NULL);
    }
    return text;
}

const char *display_ui_next_line(const char *text, int width)
{
    if (text && width >= 16) {
        collect_line(&text, width, 8, NULL);
    }
    return text;
}

static esp_err_t utf8_line(int x, int y, int width, const char **text, uint16_t color,
                           uint16_t background, bool large)
{
    if (!text || !*text || x < 0 || x >= BOARD_LCD_WIDTH ||
        width < 16 || width > BOARD_LCD_WIDTH - x || y < 0 || y > BOARD_LCD_HEIGHT - 16) {
        return ESP_ERR_INVALID_ARG;
    }
    uint32_t codepoints[BOARD_LCD_WIDTH / GLYPH_WIDTH];
    int ascii_width = large ? 8 : GLYPH_WIDTH;
    unsigned count = collect_line(text, width, ascii_width, codepoints);

    uint16_t ink = __builtin_bswap16(color);
    uint16_t paper = __builtin_bswap16(background);
    for (int top = 0; top < 16; top += STRIP_ROWS) {
        for (int i = 0; i < width * STRIP_ROWS; ++i) {
            pixels[i] = paper;
        }
        int left = 0;
        for (unsigned index = 0; index < count; ++index) {
            uint32_t codepoint = codepoints[index];
            if (codepoint >= 0xAC00 && codepoint <= 0xD7A3) {
                const uint8_t *bitmap = hangul_font + (codepoint - 0xAC00) * 32;
                for (int row = 0; row < STRIP_ROWS; ++row) {
                    const uint8_t *source = bitmap + (top + row) * 2;
                    for (int col = 0; col < 16; ++col) {
                        if (source[col / 8] & (0x80 >> (col % 8))) {
                            pixels[row * width + left + col] = ink;
                        }
                    }
                }
                left += 16;
            } else {
                const uint8_t *glyph = glyphs[codepoint >= 32 && codepoint <= 126 ? codepoint : '?'];
                for (int row = 0; row < STRIP_ROWS; ++row) {
                    int local_y = top + row - (large ? 1 : 4);
                    if (local_y >= 0 && local_y < (large ? 14 : 7)) {
                        int bit = large ? local_y / 2 : local_y;
                        for (int col = 0; col < ascii_width - 1; ++col) {
                            int source_col = large ? (col * 4 + 3) / 6 : col;
                            if (glyph[source_col] & (1 << bit)) {
                                pixels[row * width + left + col] = ink;
                            }
                        }
                    }
                }
                left += ascii_width;
            }
        }
        ESP_RETURN_ON_ERROR(draw_strip(x, y + top, width, STRIP_ROWS), TAG, "UTF-8 line");
    }
    return ESP_OK;
}

esp_err_t display_utf8_line(int x, int y, int width, const char **text, uint16_t color, uint16_t background)
{
    return utf8_line(x, y, width, text, color, background, false);
}

esp_err_t display_ui_line(int x, int y, int width, const char **text, uint16_t color, uint16_t background)
{
    return utf8_line(x, y, width, text, color, background, true);
}
