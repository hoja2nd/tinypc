#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

enum { DUEL_OPPONENTS = 7, DUEL_RARE_FIRST = 3, DUEL_ROLL_SLOTS = 1000 };

typedef struct {
    const char *name;
    uint16_t slots;
    uint16_t first_ms;
    uint16_t last_ms;
} duel_opponent_t;

extern const duel_opponent_t duel_opponents[DUEL_OPPONENTS];

typedef struct {
    uint32_t version;
    uint32_t streak;
    uint32_t best;
    uint32_t wins;
    uint32_t discovered;
    uint32_t pending;
    uint32_t fastest_plus_one;
} duel_record_t;

unsigned duel_opponent_at(unsigned slot);
unsigned duel_rank_at(uint32_t streak);
const char *duel_rank_name(unsigned level);
bool duel_shot_wins(int64_t reaction_us, int64_t rival_us);
void duel_record_start(duel_record_t *record, unsigned opponent);
void duel_record_finish(duel_record_t *record, bool won);
void duel_record_reaction(duel_record_t *record, int64_t reaction_us);
esp_err_t duel_record_load(duel_record_t *record, const char *file);
esp_err_t duel_record_save(const duel_record_t *record, const char *file);
