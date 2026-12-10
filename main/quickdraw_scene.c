#include "quickdraw_scene.h"

#include <stddef.h>
#include <stdint.h>
#include "display.h"
#include "quickdraw_rank.h"
#include "assets/quickdraw_art.inc"

enum { LANDSCAPE_WIDTH = 120, FIGHTER_WIDTH = 32, FIGHTER_HEIGHT = 38, SCALE = 2, FIGHTER_TOP = 36 };

_Static_assert(sizeof(landscape_pixels) == LANDSCAPE_WIDTH * 68 / 2, "Landscape size");
_Static_assert(sizeof(standard_frames[0]) == FIGHTER_WIDTH * FIGHTER_HEIGHT / 2, "Sprite size");
_Static_assert(sizeof(standard_frames) / sizeof(standard_frames[0]) == DUEL_DOWN + 1, "Animation poses");
_Static_assert(sizeof(standard_frames) == sizeof(outlaw_frames), "Outlaw poses");

typedef struct {
    const uint8_t *frame;
    const uint16_t *palette;
    int left;
    bool mirror;
} fighter_t;

static unsigned indexed_pixel(const uint8_t *image, unsigned width, unsigned x, unsigned y)
{
    unsigned value = image[y * (width / 2) + x / 2];
    return x % 2 ? value & 0x0f : value >> 4;
}

static void draw_row(void *context, int left, int y, int width, uint16_t *pixels)
{
    const fighter_t *fighter = context;
    int row = fighter ? (y - FIGHTER_TOP) / SCALE : 0;
    for (int col = 0; col < width; ++col) {
        int x = left + col;
        unsigned ground = indexed_pixel(landscape_pixels, LANDSCAPE_WIDTH, x / SCALE, y / SCALE);
        uint16_t color = landscape_palette[ground];
        if (fighter) {
            int source = (x - fighter->left) / SCALE;
            int tile_x = fighter->mirror ? FIGHTER_WIDTH - 1 - source : source;
            unsigned shade = indexed_pixel(fighter->frame, FIGHTER_WIDTH, tile_x, row);
            if (shade) {
                color = fighter->palette[shade];
            } else if (row >= 35 && source >= 4 && source <= 26 && (row == 36 || (source >= 8 && source <= 23))) {
                color = landscape_palette[13];
            }
        }
        pixels[col] = color;
    }
}

void quickdraw_landscape(int x, int y, int width, int height)
{
    ESP_ERROR_CHECK(display_draw_rows(x, y, width, height, draw_row, NULL));
}

void quickdraw_fighter(bool rival, unsigned opponent, duel_pose_t pose)
{
    static const uint16_t drifter[] = {0, 0x2167, 0x49a7, 0x72e9, 0xcb0c, 0x5306, 0xac4b, 0xdd4c,
                                       0x9aab, 0xd6a6, 0x21c8, 0xad94, 0x3a8b, 0x3188, 0xfe6d, 0xffd4};
    static const uint16_t veteran[] = {0, 0x2146, 0x1b0c, 0x2390, 0x4d32, 0x2169, 0x6bf3, 0xe56a,
                                        0x9a69, 0xcde8, 0x2188, 0xb575, 0x2a2a, 0x2186, 0xfe6d, 0xffd4};
    static const uint16_t bell[] = {0, 0x10c5, 0x216c, 0x39af, 0x6ad4, 0x18e7, 0x4a4d, 0xbd6c,
                                     0x794a, 0xc610, 0x214a, 0x9c93, 0x296d, 0x18e6, 0xfe6d, 0xffd4};
    static const uint16_t rose[] = {0, 0x28e6, 0x688d, 0x9910, 0xea13, 0x390a, 0xb9f3, 0xedd0,
                                      0xa30d, 0xff16, 0x2947, 0xb5f6, 0x798d, 0x30e6, 0xfe6d, 0xffd4};
    static const uint16_t ghost[] = {0, 0x318a, 0x64f0, 0xae35, 0xefbe, 0x5490, 0xbf3a, 0xeed5,
                                       0x9bf0, 0xf79c, 0x29ea, 0xc6db, 0x746d, 0x31aa, 0xfe6d, 0xffd4};
    static const uint16_t *const palettes[DUEL_OPPONENTS] = {
        practice_palette, drifter, veteran, bell, rose, ghost, outlaw_palette,
    };
    int left = rival ? 164 : 12;
    fighter_t fighter = {
        .frame = rival && opponent >= DUEL_RARE_FIRST ? outlaw_frames[pose] : standard_frames[pose],
        .palette = rival ? palettes[opponent] : player_palette,
        .left = left,
        .mirror = rival,
    };
    ESP_ERROR_CHECK(display_draw_rows(left, FIGHTER_TOP, FIGHTER_WIDTH * SCALE, FIGHTER_HEIGHT * SCALE, draw_row, &fighter));
}
