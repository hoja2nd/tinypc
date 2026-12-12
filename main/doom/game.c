// SPDX-License-Identifier: GPL-2.0-only
// TinyPC adapter for PixelRoot32's linuxdoom-1.10 port. See NOTICE.
#include "game.h"
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include "p_map.h"
#include "p_spec.h"
#include "p_enemy.h"
#include "p_inter.h"
#include "palflash.h"
#include "r_psprite.h"
#include "r_tables.h"
#include "r_plane.h"
#include "r_segs.h"

typedef struct { unsigned offset, size; } lump_t;
typedef struct { r_name_t key; unsigned offset; uint16_t w, h; uint8_t flags; } texture_t;
typedef struct { r_name_t key; lump_t data; uint8_t flip; } patch_t;
#include "game_index.h"

#define COUNT(a) (sizeof(a) / sizeof((a)[0]))
// Pointer-rich thinkers are larger on a 64-bit development host.
enum { W = R_SCREEN_WIDTH, H = R_VIEW_HEIGHT, ZONE = (sizeof(void *) == 4 ? 88 : 128) * 1024,
       PLANES = 72, DRAWSEGS = 160, CLIPS = 3840, VISIBLE = 128, OBJECTS = 192 };

struct doom_game {
    const uint8_t *data;
    g_level_state_t state;
    doom_map_t map;
    p_level_t level;
    int last_use;
    void *arena;
    size_t arena_size;
    r_view_state_t view;
    r_light_t light;
    r_draw_surface_t surface;
    r_view_storage_t storage;
    r_walltex_t wall[COUNT(walls)];
    r_flat_t flat[COUNT(flats)];
    r_sprite_patch_t sprite[COUNT(patches)];
    r_sprite_proofs_t proofs;
    r_sprite_t *objects;
    r_clip_range_t ranges[R_MAX_CLIP_SEGS];
    int16_t upper[W], lower[W];
    uint8_t covered[W];
    uint8_t visible[512];
    uint16_t rgb[256];
};

unsigned doom_data_bytes(void) { return GAME_BYTES; }
const uint8_t *doom_digest(void) { return game_sha; }
p_level_t *doom_world(doom_game_t *g) { return &g->level; }
unsigned doom_map_number(doom_game_t *g) { return g->state.map; }

static int lookup(const void *table, unsigned stride, int count, r_name_t key)
{
    int start = 0;
    while (start < count) {
        int mid = (start + count) / 2;
        r_name_t value = *(const r_name_t *)((const uint8_t *)table + mid * stride);
        if (key == value) return mid;
        if (key < value) count = mid;
        else start = mid + 1;
    }
    return -1;
}
#define FIND(a, key) lookup(a, sizeof(a[0]), COUNT(a), key)

static r_name_t uppercase(r_name_t name)
{
    for (unsigned shift = 0; shift < 64; shift += 8) {
        unsigned ch = (name >> shift) & 255;
        if (ch >= 'a' && ch <= 'z') name -= (r_name_t)32 << shift;
    }
    return name;
}

static const r_walltex_t *wall(void *ctx, r_name_t name)
{
    int i = FIND(walls, name);
    if (i < 0) i = FIND(walls, uppercase(name));
    return i < 0 ? NULL : &((doom_game_t *)ctx)->wall[i];
}
static const r_flat_t *flat(void *ctx, r_name_t name)
{
    int i = FIND(flats, name);
    if (i < 0) i = FIND(flats, uppercase(name));
    return i < 0 ? NULL : &((doom_game_t *)ctx)->flat[i];
}
static const r_sprite_patch_t *sprite(void *ctx, r_name_t name)
{
    // The live object list has already resolved each patch.
    return name >= COUNT(patches) ? NULL : &((doom_game_t *)ctx)->sprite[name];
}
static const uint8_t *weapon(void *ctx, const char *name, size_t *size)
{
    uint8_t padded[8] = {0};
    memcpy(padded, name, 6);
    int i = FIND(weapons, r_pack_name(padded));
    if (i < 0) return NULL;
    *size = weapons[i].data.size;
    return ((doom_game_t *)ctx)->data + weapons[i].data.offset;
}

static bool load(doom_game_t *g, unsigned number, unsigned skill, g_level_next_t *next)
{
    if (number < 1 || number > COUNT(maps) || skill > P_SKILL_NIGHTMARE) return false;
    doom_map_source_t src;
    for (unsigned i = 0; i < DOOM_MAP_LUMP_COUNT; i++) {
        lump_t lump = maps[number-1][i];
        src.data[i] = g->data + lump.offset;
        src.size[i] = lump.size;
    }
    p_level_t *level = &g->level;
    p_level_unbind_render(&g->map);
    if (doom_map_open(&g->map, &src) != DOOM_MAP_OK) return false;
    if (next) {
        p_player_t prev = level->playerState;
        if (g_do_world_done(level, &g->state, next, &g->map) != G_LEVEL_OK) return false;
        // Carry equipment across maps, leaving keys and temporary powers behind.
        p_player_t *p = &level->playerState;
        p->health = p->mo->health = prev.health;
        p->armorpoints = prev.armorpoints;
        p->armortype = prev.armortype;
        p->backpack = prev.backpack;
        p->readyweapon = prev.readyweapon;
        p->pendingweapon = P_WP_NOCHANGE;
        memcpy(p->ammo, prev.ammo, sizeof p->ammo);
        memcpy(p->maxammo, prev.maxammo, sizeof p->maxammo);
        memcpy(p->weaponowned, prev.weaponowned, sizeof p->weaponowned);
        p->pspritesStarted = 0;
    } else {
        p_spawn_rules_t rules = p_spawn_rules_default();
        rules.skill = (p_skill_t)skill;
        g_level_state_init(&g->state, 1, number);
        int code = p_level_init(level, &g->map, g->arena, g->arena_size, &rules);
        if (code != P_SETUP_OK || p_spawn_specials(level) != P_SPEC_OK || !level->player) {
            printf("doom: map=%u setup=%d\n", number, code);
            return false;
        }
    }
    if (level->stats.spawnFailed || z_stats(&level->zone).failures) {
        printf("doom: incomplete spawn on E1M%u\n", number);
        return false;
    }
    g->last_use = -1;
    p_level_bind_render(level, &g->map);
    return level->sectorCount <= COUNT(g->visible) &&
           r_bsp_init(&g->view, &g->map, &g->storage) == R_BSP_OK;
}

void doom_free(doom_game_t *g)
{
    if (!g) return;
    p_level_unbind_render(&g->map);
    p_level_shutdown(&g->level);
    free(g->objects);
    free(g->storage.visSprites);
    free(g->storage.clipPool);
    free(g->storage.drawsegs);
    free(g->storage.planes.planes);
    free(g->arena);
    free(g);
}

doom_game_t *doom_open(const uint8_t *data, unsigned skill, unsigned map)
{
    // Reserve the contiguous framebuffer with the level arena up front.
    // Even the largest free region can split while allocating smaller tables.
    void *arena = NULL;
    size_t bytes = ZONE;
    for (;;) {
#ifdef ESP_PLATFORM
        arena = aligned_alloc(ZONE_ALIGNMENT, bytes + W*H);
#else
        arena = malloc(bytes + W*H);
#endif
        if (arena) break;
        if (bytes <= 80*1024) return NULL;
        bytes -= 4*1024;
    }
    r_visplane_t *planes = malloc(PLANES * sizeof *planes);
    doom_game_t *g = calloc(1, sizeof *g);
    if (!g || !planes) {
        free(g);
        free(planes);
        free(arena);
        return NULL;
    }
    g->data = data;
    g->arena = arena;
    g->arena_size = bytes;
    g->storage = (r_view_storage_t){
        .visible = g->visible,
        .drawsegs = malloc(DRAWSEGS * sizeof(r_drawseg_t)), .drawsegCapacity = DRAWSEGS,
        .clipRanges = g->ranges, .clipRangeCapacity = COUNT(g->ranges),
        .ceilingClip = g->upper, .floorClip = g->lower,
        .clipPool = malloc(CLIPS * sizeof(int16_t)), .clipPoolCapacity = CLIPS,
        .visSprites = malloc(VISIBLE * sizeof(r_vissprite_t)), .visSpriteCapacity = VISIBLE,
        .spriteProofs = &g->proofs,
    };
    g->storage.planes.capacity = PLANES;
    g->storage.planes.planes = planes;
    g->objects = malloc(OBJECTS * sizeof(r_sprite_t));
    g->surface = (r_draw_surface_t){.pixels = (uint8_t *)arena + bytes, .width = W, .height = H,
                                    .covered = g->covered};
    if (!g->storage.drawsegs || !g->storage.clipPool || !g->storage.visSprites || !g->objects ||
        r_light_init(&g->light, data + COLOR_OFFSET, 34 * 256) != R_LIGHT_OK || !load(g, map, skill, NULL)) {
        printf("doom: allocation zone=%u seg=%d clip=%d vis=%d objects=%d\n",
               (unsigned)bytes, !!g->storage.drawsegs, !!g->storage.clipPool,
               !!g->storage.visSprites, !!g->objects);
        doom_free(g);
        return NULL;
    }
    for (unsigned i = 0; i < COUNT(walls); ++i) {
        const texture_t *t = &walls[i];
        const uint8_t *pixels = data + t->offset;
        g->wall[i] = (r_walltex_t){pixels, t->flags ? pixels + t->w*128 : NULL,
                                   t->w, t->h, r_texture_width_mask(t->w), 127};
    }
    for (unsigned i = 0; i < COUNT(flats); ++i)
        g->flat[i] = (r_flat_t){data + flats[i].offset, 64, 64, 63, 63};
    for (unsigned i = 0; i < COUNT(patches); ++i)
        g->sprite[i] = (r_sprite_patch_t){data + patches[i].data.offset, patches[i].data.size};
    return g;
}

// Called from the engine's P_UseSpecialLine dispatch, including monster attempts.
int tiny_unlocked(const p_level_t *level, int special, int player)
{
    int key;
    switch (special) {
    case 26: case 32: case 99: case 133: key = P_IT_BLUECARD; break;
    case 27: case 34: case 136: case 137: key = P_IT_YELLOWCARD; break;
    case 28: case 33: case 134: case 135: key = P_IT_REDCARD; break;
    default: return 1;
    }
    return player && (level->playerState.cards[key] || level->playerState.cards[key+3]);
}

// Missing E1M8 actions in the pinned core. See linuxdoom-1.10/p_enemy.c.
void tiny_baron(p_mobj_context_t *world, r_mobj_t *actor, int death)
{
    if (!death) {
        if (!actor->target) return;
        if (p_check_melee_range(world, actor)) {
            int damage = 10 * (1 + p_random(world->random) % 8);
            p_damage_mobj(world, actor->target, actor, actor, damage);
        } else {
            p_spawn_missile(world, actor, actor->target, MT_BRUISERSHOT);
        }
        return;
    }
    p_level_t *level = world->level;
    if (!level || level->playerState.health <= 0 || actor->type != MT_BRUISER) return;
    for (const r_mobj_t *m = p_level_first_mobj(level); m; m = p_level_next_mobj(m))
        if (m->type == MT_BRUISER && m->health > 0) return;
    extern void tiny_lower_666(p_mobj_context_t *);
    tiny_lower_666(world);
}

// Single-player actions absent in the pinned port, following linuxdoom-1.10.
void tiny_saw(p_mobj_context_t *world, p_player_t *player)
{
    r_mobj_t *mo = player->mo, *victim = NULL;
    int damage = 2 * (1 + p_random(world->random) % 10);
    int jitter = p_random(world->random);
    jitter -= p_random(world->random);
    angle_t angle = mo->angle + ((angle_t)jitter << 18);
    fixed_t slope = p_aim_line_attack(world, mo, angle, P_MELEERANGE+1, &victim);
    p_line_attack(world, mo, angle, P_MELEERANGE+1, slope, damage);
    if (!victim) return;
    angle_t bearing = p_point_to_angle(victim->x - mo->x, victim->y - mo->y);
    int32_t delta = (int32_t)(bearing - mo->angle);
    int32_t step = ANG90 / 20;
    if (delta < -step) mo->angle -= step;
    else if (delta > step) mo->angle += step;
    else mo->angle = bearing + (delta < 0 ? ANG90/21 : -(angle_t)(ANG90/21));
    mo->flags |= MF_JUSTATTACKED;
}

void tiny_respawn(p_mobj_context_t *world, r_mobj_t *corpse)
{
    if (corpse->movecount < 12*35) ++corpse->movecount;
    if (corpse->movecount < 12*35 || (world->level->leveltime & 31) ||
        p_random(world->random) > 4) return;
    fixed_t x = corpse->spawnpoint.x * FRACUNIT, y = corpse->spawnpoint.y * FRACUNIT;
    p_position_result_t position;
    if (!p_check_position(world, corpse, x, y, &position)) return;
    p_spawn_mobj(world, corpse->x, corpse->y, ONFLOORZ, MT_TFOG, NULL);
    p_spawn_mobj(world, x, y, ONFLOORZ, MT_TFOG, NULL);
    r_mobj_t *live = p_spawn_mobj(world, x, y, ONFLOORZ, corpse->type, NULL);
    if (!live) return;
    live->spawnpoint = corpse->spawnpoint;
    live->angle = ANG45 * (angle_t)(live->spawnpoint.angle / 45);
    if (live->spawnpoint.options & MTF_AMBUSH) live->flags |= MF_AMBUSH;
    live->reactiontime = 18;
    p_remove_mobj(world, corpse);
}

static int use_target(doom_game_t *g)
{
    unsigned map = g->state.map;
    r_mobj_t *mo = g->level.player;
    int x = mo->x >> FRACBITS, y = mo->y >> FRACBITS;
    for (unsigned i = use_offset[map-1]; i < use_offset[map]; i++) {
        const int16_t *box = use_bounds[i];
        if (x >= box[0] && y >= box[1] && x <= box[2] && y <= box[3])
            return tiny_use_target(&g->level.context, mo);
    }
    return -1;
}

int doom_tic(doom_game_t *g, doom_input_t input)
{
    p_level_t *l = &g->level;
    p_player_t *p = &l->playerState;
    p_ticcmd_t cmd = {.angleturn = input.turn, .forwardmove = input.forward ? 25 : 0,
                      .buttons = input.attack ? BT_ATTACK : 0};
    if (p->playerstate == P_PST_LIVE) {
        if (l->player->flags & MF_JUSTATTACKED) {
            l->player->flags &= ~MF_JUSTATTACKED;
            // Preserve a queued turn even during the chainsaw's forward lunge.
            cmd.forwardmove = 0xc800 / 512;
        }
        if (input.cycle) {
            int from = p->pendingweapon == P_WP_NOCHANGE ? p->readyweapon : p->pendingweapon;
            for (int n = 1; n < P_NUMWEAPONS; n++) {
                int w = (from + n) % P_NUMWEAPONS;
                if (p->weaponowned[w]) {
                    p->pendingweapon = w;
                    break;
                }
            }
        }
        int target = use_target(g);
        if (target < 0) g->last_use = -1;
        else if (target != g->last_use && !p->usedown) {
            cmd.buttons |= BT_USE;
            g->last_use = target;
        }
    } else if (input.attack || input.forward) {
        cmd.buttons = BT_USE;
    }
    if (p_level_tic(l, &cmd, NULL) != P_TICK_OK) return -1;
    if (p->playerstate == P_PST_REBORN)
        return load(g, g->state.map, l->rules.skill, NULL) ? 0 : -2;
    if (l->exitRequest != P_EXIT_NONE) {
        g_level_next_t next = {0};
        g_exit_from_level(&g->state, l);
        if (!g_completed_next(&g->state, &next)) return next.victory ? 1 : -3;
        return load(g, next.map, l->rules.skill, &next) ? 0 : -4;
    }
    return 0;
}

static int collect(doom_game_t *g, const r_view_params_t *view)
{
    int count = 0;
    for (const r_mobj_t *m = p_level_first_mobj(&g->level); m; m = p_level_next_mobj(m)) {
        if (m == g->level.player || m->thinker.removed || (unsigned)m->sprite >= NUM_SPRITES ||
            (unsigned)m->sector >= g->level.sectorCount || !g->visible[m->sector] ||
            m->type == MT_TELEPORTMAN || (m->flags & MF_NOSECTOR)) continue;
        fixed_t dx = m->x - view->x, dy = m->y - view->y;
        if (fixed_mul(dx, r_fine_cosine(view->angle)) +
            fixed_mul(dy, r_fine_sine[view->angle >> ANGLETOFINESHIFT]) < R_SPRITE_MINZ) continue;
        uint8_t name[8] = {0};
        memcpy(name, sprnames[m->sprite], 4);
        name[4] = 'A' + (m->frame & 0x7fff);
        name[5] = '0';
        int i = FIND(patches, r_pack_name(name));
        if (i < 0) {
            angle_t bearing = p_point_to_angle(dx, dy);
            name[5] = '1' + ((bearing - m->angle + (ANG45/2u)*9u) >> 29);
            i = FIND(patches, r_pack_name(name));
        }
        if (i < 0) continue;
        if (count == OBJECTS) return -1;
        g->objects[count++] = (r_sprite_t){m->x, m->y, m->z, m->angle, i,
            g->level.sectors[m->sector].lightLevel, patches[i].flip, (m->frame & 0x8000) != 0, 0};
    }
    return count;
}

int doom_render(doom_game_t *g)
{
    p_player_t *p = &g->level.playerState;
    r_mobj_t *mo = p->mo;
    r_view_params_t v = {mo->x, mo->y, p->viewz, mo->angle, p->extralight,
                          r_pack_name((const uint8_t *)"F_SKY1\0\0")};
    r_tex_source_t tex = {.resolve = wall, .context = g, .resolveFlat = flat, .flatContext = g,
                          .skyTexture = r_pack_name((const uint8_t *)"SKY1\0\0\0\0")};
    r_sprite_source_t source = {sprite, g};
    r_wall_plan_t plan = {0};
    r_masked_stats_t stats;
    r_view_state_t *view = &g->view;
    r_draw_surface_t *s = &g->surface;
    memset(g->covered, 0, W);
    memset(g->visible, 0, g->level.sectorCount);
    memset(s->pixels, 0, W*H);
    int rc = r_bsp_render(view, &v);
    if (rc) return 100 + rc;
    if ((rc = r_wall_preflight(view, &tex, &plan))) return 200 + rc;
    if ((rc = r_wall_draw(view, s, &tex, &g->light, &plan))) return 300 + rc;
    if ((rc = r_plane_draw(view, s, &tex, &g->light))) return 400 + rc;
    int n = collect(g, &v);
    if (n < 0) return 500;
    if ((rc = r_masked_emit(view, s, &tex, &g->light, g->objects, n, &source, &stats))) return 500 + rc;
    if (r_psprites_draw(view, s, &g->light, p, g->level.sectors[mo->sector].lightLevel,
                        p->extralight, weapon, g, NULL)) return 600;
    const uint8_t *pal = g->data + PALETTE_OFFSET + 768 * palflash_index(p);
    for (int i = 0; i < 256; ++i, pal += 3)
        g->rgb[i] = ((pal[0] & 248) << 8) | ((pal[1] & 252) << 3) | (pal[2] >> 3);
    return 0;
}

void doom_row(void *ctx, int x, int y, int width, uint16_t *line)
{
    doom_game_t *g = ctx;
    const uint8_t *src = g->surface.pixels + y * H / 123 * W;
    for (int i = 0; i < width; ++i) line[i] = g->rgb[src[(x+i) * W / 240]];
}
