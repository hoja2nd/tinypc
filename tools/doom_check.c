// SPDX-License-Identifier: GPL-2.0-only
// Host-only checks. Link the same core and game.c as the ESP-IDF build.
#include "game.h"
#include <stdio.h>
#include <stdlib.h>

static int check_map(const uint8_t *data, int skill, int map, int sweep)
{
    doom_game_t *g = doom_open(data, skill, map);
    if (!g) return -1;
    int result = 0;
    for (int i = 0; !result && i < (sweep ? 40 : 180); ++i) {
        doom_input_t cmd = {.turn = i >= 40 && i % 2 ? 1820 : 0,
                            .attack = i >= 55, .forward = i > 105};
        result = doom_tic(g, cmd);
        if (!sweep && !result) result = doom_render(g);
    }
    // Separate projection stress test. No gameplay claims for relocated views.
    p_level_t *l = doom_world(g);
    if (sweep && !result) {
        for (const r_mobj_t *m = p_level_first_mobj(l); m && !result; m = p_level_next_mobj(m)) {
            if (m == l->player) continue;
            l->player->x = m->x;
            l->player->y = m->y;
            l->player->sector = m->sector;
            l->playerState.viewz = m->floorz + 41 * FRACUNIT;
            for (int i = 0; i < 8 && !result; ++i) {
                l->player->angle = ANG45 * i;
                result = doom_render(g);
            }
        }
    }
    if (z_stats(&l->zone).failures) result = -2;
    doom_free(g);
    return result;
}

int main(void)
{
    FILE *f = fopen("build-doom-source/game.bin", "rb");
    size_t bytes = doom_data_bytes();
    uint8_t *data = malloc(bytes);
    if (!f || !data || fread(data, 1, bytes, f) != bytes || fgetc(f) != EOF) return 1;
    fclose(f);
    for (int test = 0; test < 6; ++test) {
        for (int map = 1; map <= 9; ++map) {
            int rc = check_map(data, test == 5 ? 3 : test, map, test == 5);
            if (rc) {
                fprintf(stderr, "test=%d map=%d result=%d\n", test, map, rc);
                return 2;
            }
        }
    }
    free(data);
    puts("45 map/skill runs and 9 viewpoint sweeps passed");
    return 0;
}
