#include "quickdraw_scene.h"

#include <stddef.h>
#include <stdint.h>
#include "display.h"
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

void quickdraw_fighter(bool rival, bool outlaw, duel_pose_t pose)
{
    int left = rival ? 164 : 12;
    fighter_t fighter = {
        .frame = rival && outlaw ? outlaw_frames[pose] : standard_frames[pose],
        .palette = !rival ? player_palette : outlaw ? outlaw_palette : practice_palette,
        .left = left,
        .mirror = rival,
    };
    ESP_ERROR_CHECK(display_draw_rows(left, FIGHTER_TOP, FIGHTER_WIDTH * SCALE, FIGHTER_HEIGHT * SCALE, draw_row, &fighter));
}
