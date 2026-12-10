#pragma once

#include <stdbool.h>

typedef enum {
    DUEL_IDLE, DUEL_BREATHE, DUEL_AIM, DUEL_FIRE, DUEL_HIT, DUEL_TUMBLE, DUEL_DOWN,
} duel_pose_t;

void quickdraw_landscape(int x, int y, int width, int height);
void quickdraw_fighter(bool rival, unsigned opponent, duel_pose_t pose);
