"""Build the local, offline Episode 1 data and prepare the pinned GPLv2 C core."""
# SPDX-License-Identifier: GPL-2.0-only
import argparse
import hashlib
import shutil
import struct
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
OUT = ROOT / "build-doom-source"
REV = "8dd93ff6ab3fe43e25e847317421bbfabbb0075c"
REPO = "https://github.com/PixelRoot32-Game-Engine/PixelRoot32-Demo-Projects.git"
SHA = "1d7d43be501e67d927e415e0b8f3e29c3bf33075e859721816f652a526cac771"
WIDTH, HEIGHT = 192, 100


def fetch():
    path = OUT / "upstream"
    if not path.exists():
        subprocess.run(["git", "clone", "--filter=blob:none", "--no-checkout", REPO, path], check=True)
        subprocess.run(["git", "sparse-checkout", "set", "games/doom"], cwd=path, check=True)
    subprocess.run(["git", "checkout", "--detach", REV], cwd=path, check=True)
    return path


def edit(path, *pairs):
    data = path.read_text(encoding="utf8")
    for before, after in pairs:
        if before not in data:
            raise ValueError(f"unexpected upstream version in {path}")
        data = data.replace(before, after)
    path.write_text("/* Modified for TinyPC 2026-12-12, see tools/prepare_doom.py */\n" + data, encoding="utf8")


def core(src):
    import gen_r_tables as tables
    dest = OUT / "core"
    dest.mkdir(exist_ok=True)
    for f in (src / "lib/doom").iterdir():
        if f.suffix in (".h", ".c", ".inc") or f.name == "NOTICE":
            shutil.copyfile(f, dest / f.name)
    shutil.copyfile(src / "LICENSE", dest / "LICENSE")
    tables.SCREEN_WIDTH = tables.VIEWWIDTH = WIDTH
    tables.SCREEN_HEIGHT = HEIGHT
    sys.argv = ["gen_r_tables", "--out", str(dest / "r_tables.c")]
    if tables.main():
        raise RuntimeError("projection tables")
    edit(dest / "r_defs.h", ("R_SCREEN_WIDTH 320", f"R_SCREEN_WIDTH {WIDTH}"),
         ("R_SCREEN_HEIGHT 200", f"R_SCREEN_HEIGHT {HEIGHT}"))
    edit(dest / "r_bsp.h", ("typedef struct r_view_storage {",
        "typedef struct r_view_storage {\n    uint8_t *visible;"))
    edit(dest / "r_bsp.c", ("state->frontSector = sectorIndex;",
        "state->frontSector = sectorIndex;\n    state->storage.visible[sectorIndex] = 1;"))
    edit(dest / "r_plane.h", ("R_PLANE_SKY_ISCALE FRACUNIT",
                              "R_PLANE_SKY_ISCALE (320 * FRACUNIT / R_SCREEN_WIDTH)"))
    edit(dest / "r_things.c",
         ("fixed_mul(tx, FRACUNIT)", "fixed_mul(tx, R_SCREEN_WIDTH * FRACUNIT / 320)"),
         ("v->scale = FRACUNIT;", "v->scale = R_SCREEN_WIDTH * FRACUNIT / 320;"),
         ("v->xiscale = FRACUNIT;", "v->xiscale = 320 * FRACUNIT / R_SCREEN_WIDTH;"))
    edit(dest / "p_spec.c", ("if (side != 0 && special != 124) {",
        """extern int tiny_unlocked(const p_level_t *, int, int);
    if (!tiny_unlocked(level, special, byPlayer)) return 0;
    if (side != 0 && special != 124) {"""))
    edit(dest / "p_pspr.c", ("case A_Punch:", """case A_Saw: {
            extern void tiny_saw(p_mobj_context_t *, struct p_player *);
            tiny_saw(world, player);
            return;
        }
        case A_Punch:"""))
    edit(dest / "p_mobj.c",
         ("mobj->tics = st->tics;", """mobj->tics = st->tics;
        if (world->rules.skill == P_SKILL_NIGHTMARE &&
            state >= S_SARG_RUN1 && state <= S_SARG_PAIN2) mobj->tics /= 2;"""),
         ("th->angle = an;\n    an >>= ANGLETOFINESHIFT;", """th->angle = an;
    fixed_t speed = world->rules.skill == P_SKILL_NIGHTMARE &&
        (type == MT_TROOPSHOT || type == MT_BRUISERSHOT) ? 20 * FRACUNIT : mobjinfo[type].speed;
    an >>= ANGLETOFINESHIFT;"""),
         ("fixed_mul(mobjinfo[type].speed,\n                         r_fine_sine[an +", "fixed_mul(speed,\n                         r_fine_sine[an +"),
         ("fixed_mul(mobjinfo[type].speed, r_fine_sine[an]);", "fixed_mul(speed, r_fine_sine[an]);"),
         ("dist = dist / mobjinfo[type].speed;", "dist = dist / speed;"),
         ("/* A state with tics == -1 is permanent (upstream's else branch is the\n     * nightmare respawn, which is not ported). */",
          """else if (world->rules.skill == P_SKILL_NIGHTMARE && (mobj->flags & MF_COUNTKILL)) {
        extern void tiny_respawn(p_mobj_context_t *, r_mobj_t *);
        tiny_respawn(world, mobj);
    }"""))
    edit(dest / "p_action.c", ("case A_TroopAttack:", """case A_BruisAttack:
        case A_BossDeath: {
            extern void tiny_baron(p_mobj_context_t *, r_mobj_t *, int);
            tiny_baron(world, mobj, action == A_BossDeath);
            if (stats) { stats->calls++; stats->done++; }
            return P_ACTION_DONE;
        }
        case A_TroopAttack:"""))
    edit(dest / "p_floor.c", ("/* --- EV_DoDonut", """void tiny_lower_666(p_mobj_context_t *world) {
    int sector = -1;
    while ((sector = p_find_sector_from_line_tag(world, 666, sector)) >= 0) {
        if (!world->sectors[sector].specialdata)
            start_floor(world, sector, 0, P_FLOOR_LOWER_TO_LOWEST);
    }
}

/* --- EV_DoDonut"""))
    # Query the first reachable target through the very same trace as BT_USE.
    # Avoid copying the ray logic or bypassing the engine's side/key checks.
    edit(dest / "p_map.c",
         ("void p_use_lines(p_mobj_context_t* world, r_mobj_t* mobj) {",
          "static void trace_use(p_mobj_context_t* world, r_mobj_t* mobj, int *target) {"),
         ("if (world->specStats != NULL) {\n                    world->specStats->useLineHits",
          """if (target || mobj->player) {
                    line_geometry(world->map, &line, &v1, &v2, &lineDx, &lineDy);
                    if (point_on_line_side(mobj->x, mobj->y, &v1, lineDx, lineDy)) return;
                    int special = current_line_special(world, bestLine, &line);
                    if (special == 11 || special == 51) {
                        /* Within 22.5 degrees of the inward normal. */
                        angle_t normal = p_point_to_angle(lineDx, lineDy) + ANG90;
                        if (mobj->angle - normal + ANG45/2u > ANG45) return;
                    }
                    if (target) {
                        *target = bestLine;
                        return;
                    }
                }
                if (world->specStats != NULL) {
                    world->specStats->useLineHits"""),
         ("/* --- Shooting and aiming", """void p_use_lines(p_mobj_context_t* world, r_mobj_t* mobj) {
    trace_use(world, mobj, NULL);
}
int tiny_use_target(p_mobj_context_t* world, r_mobj_t* mobj) {
    int target = -1;
    trace_use(world, mobj, &target);
    return target;
}

/* --- Shooting and aiming"""))


def pack(src, wad):
    import whd_encode as whd
    import bake_graphics as bake
    _, lumps, raw = whd.read_wad(wad)
    if hashlib.sha256(raw).hexdigest() != SHA:
        raise ValueError("Requires the unmodified shareware 1.9 DOOM1.WAD")
    names = [l.name for l in lumps]
    data = {l.name: l.data for l in lumps}
    levels = [f"E1M{i}" for i in range(1, 10)]
    image = bytearray()
    header = ["/* Local index generated from the user's IWAD. Do not redistribute. */"]

    def store(payload):
        image.extend(bytes(-len(image) % 4))
        start = len(image)
        image.extend(payload)
        return start

    def record(payload):
        return f"{{{store(payload)}, {len(payload)}}}"

    def key(name):
        return f"0x{int.from_bytes(name.encode('ascii').ljust(8, bytes(1)), 'big'):016x}ULL"

    header.append(f"#define PALETTE_OFFSET {store(data['PLAYPAL'])}")
    header.append(f"#define COLOR_OFFSET {store(data['COLORMAP'])}")
    header.append("static const lump_t maps[9][10] = {")
    for level in levels:
        idx = names.index(level) + 1
        header.append("{" + ",".join(record(l.data) for l in lumps[idx:idx+10]) + "},")
    header.append("};")
    # Conservative bounds only. The engine still resolves walls, keys, side and distance.
    header.append("static const int16_t use_bounds[][4] = {")
    offsets = [0]
    for level in levels:
        idx = names.index(level)
        vertices = list(struct.iter_unpack("<hh", lumps[idx+4].data))
        count = offsets[-1]
        for a, b, _, special, *_ in struct.iter_unpack("<7H", lumps[idx+2].data):
            if special:
                x, y = vertices[a]
                u, v = vertices[b]
                header.append(f"{{{min(x,u)-65},{min(y,v)-65},{max(x,u)+65},{max(y,v)+65}}},")
                count += 1
        offsets.append(count)
    header.append("};")
    header.append("static const unsigned use_offset[] = {" + ",".join(map(str, offsets)) + "};")
    graphics = bake.bake_union(lumps, levels)
    for flat in (False, True):
        group = "flats" if flat else "walls"
        header.append(f"static const texture_t {group}[] = {{")
        for item in sorted(graphics.items, key=lambda i: i.name):
            if (item.kind == bake.KIND_FLAT) != flat:
                continue
            addr = store(item.payload or data[item.name])
            header.append(f"{{{key(item.name)}, {addr}, {item.width}, {item.rows}, {item.flags}}},")
        header.append("};")

    # All E1 rotations, including the back half of paired mirrored patches.
    sprites = {}
    for name in names[names.index("S_START")+1:names.index("S_END")]:
        if len(name) not in (6, 8):
            raise ValueError(name)
        part = record(data[name])
        for pos in range(4, len(name), 2):
            sprites[name[:4] + name[pos:pos+2]] = (part, int(pos == 6))
    header.append("static const patch_t patches[] = {")
    for name, (part, flip) in sorted(sprites.items()):
        header.append(f"{{{key(name)}, {part}, {flip}}},")
    header.append("};")
    header.append("static const patch_t weapons[] = {")
    for name in sorted((src / "tools/weapon_lumps.txt").read_text().splitlines()):
        if name and not name.startswith("#"):
            header.append(f"{{{key(name)}, {record(data[name])}, 0}},")
    header.append("};")
    if len(image) > 0x320000:
        raise ValueError(f"Data would exceed the reserved region: {len(image)}")
    header.append(f"#define GAME_BYTES {len(image)}")
    header.append("static const uint8_t game_sha[] = {" + ",".join(map(str, hashlib.sha256(image).digest())) + "};")
    (OUT / "game.bin").write_bytes(image)
    (OUT / "game_index.h").write_text("\n".join(header) + "\n")
    print(f"Episode 1: {len(image)} bytes, {len(sprites)} sprite views")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("wad", type=Path)
    parser.add_argument("--checkout", type=Path)
    args = parser.parse_args()
    OUT.mkdir(exist_ok=True)
    repo = args.checkout or fetch()
    if subprocess.check_output(["git", "rev-parse", "HEAD"], cwd=repo, text=True).strip() != REV:
        raise ValueError("Unexpected upstream revision")
    src = repo / "games/doom"
    sys.path.insert(0, str(src / "tools"))
    core(src)
    pack(src, args.wad)
