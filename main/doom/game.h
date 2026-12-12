// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "g_game.h"
#include "r_defs.h"

typedef struct {
    int16_t turn;
    bool forward, attack, cycle;
} doom_input_t;

typedef struct doom_game doom_game_t;
doom_game_t *doom_open(const uint8_t *data, unsigned skill, unsigned map);
void doom_free(doom_game_t *game);
int doom_tic(doom_game_t *game, doom_input_t input);
int doom_render(doom_game_t *game);
p_level_t *doom_world(doom_game_t *game);
unsigned doom_map_number(doom_game_t *game);
void doom_row(void *game, int x, int y, int width, uint16_t *line);
unsigned doom_data_bytes(void);
const uint8_t *doom_digest(void);
int tiny_use_target(p_mobj_context_t *world, r_mobj_t *player);
