"""Bake the original Quickdraw artwork into four-bit texture data."""

from pathlib import Path
from random import Random


LANDSCAPE = [
    "272037", "49334d", "6c4157", "92515b", "bd6963", "eb9762", "ffd184", "614653",
    "513747", "382b38", "73484a", "a16753", "bf815c", "8e5d52", "65454b", "e4a36c",
]
PLAYER = [
    "000000", "262330", "23474d", "386765", "64ab96", "6e4438", "c48e60", "edb380",
    "9c644f", "d9b37f", "243042", "83a4ad", "384858", "393039", "ffd06a", "fff6be",
]
PRACTICE = [
    "000000", "302632", "75493b", "9a614a", "c7845d", "5b3e43", "a3725a", "e7a77b",
    "8c5b4f", "5d8e8b", "30273a", "b1a0a4", "584859", "443440", "ffd06a", "fff6be",
]
OUTLAW = [
    "000000", "221d2e", "4d3154", "76405e", "b06670", "302438", "73506c", "e5a37a",
    "825344", "ead0a7", "2b2539", "98a4b6", "454154", "342d3a", "ffd06a", "fff6be",
]


class Art:
    def __init__(self, width, height):
        self.width = width
        self.height = height
        self.pixels = [0] * (width * height)

    def dot(self, x, y, color):
        if 0 <= x < self.width and 0 <= y < self.height:
            self.pixels[y * self.width + x] = color

    def rect(self, x, y, width, height, color):
        for row in range(y, y + height):
            for col in range(x, x + width):
                self.dot(col, row, color)

    def poly(self, points, color):
        for y in range(min(y for _, y in points), max(y for _, y in points) + 1):
            intersections = []
            for (ax, ay), (bx, by) in zip(points, points[1:] + points[:1]):
                if min(ay, by) <= y < max(ay, by):
                    intersections.append(ax + (y - ay) * (bx - ax) // (by - ay))
            intersections.sort()
            for left, right in zip(intersections[::2], intersections[1::2]):
                self.rect(left, y, right - left + 1, 1, color)

    def packed(self):
        return [a << 4 | b for a, b in zip(self.pixels[::2], self.pixels[1::2])]


def landscape():
    art = Art(120, 68)
    for start, end, color in [(0, 6, 0), (6, 13, 1), (13, 20, 2), (20, 28, 3), (28, 37, 4), (37, 47, 5)]:
        art.rect(0, start, 120, end - start, color)
    for y in range(12, 44):
        for x in range(41, 78):
            if (x - 59) ** 2 + (y - 29) ** 2 < 16 ** 2:
                art.dot(x, y, 6 if y < 33 or y % 3 else 5)
    art.rect(6, 15, 23, 1, 3)
    art.rect(12, 16, 16, 1, 3)
    art.rect(84, 20, 27, 1, 4)
    art.rect(89, 21, 27, 1, 4)
    art.rect(73, 33, 33, 1, 5)
    art.poly([(0, 41), (7, 29), (20, 29), (24, 34), (36, 34), (43, 39),
              (53, 42), (63, 42), (71, 39), (79, 32), (95, 32), (102, 39),
              (110, 38), (120, 34), (120, 55), (0, 55)], 7)
    art.poly([(0, 42), (13, 36), (22, 36), (30, 42), (45, 43), (53, 45),
              (72, 45), (85, 41), (96, 41), (110, 36), (120, 37), (120, 56), (0, 56)], 8)
    art.rect(0, 46, 120, 22, 11)
    art.poly([(57, 46), (64, 46), (77, 50), (85, 56), (111, 68), (10, 68), (35, 56), (44, 50)], 12)
    art.rect(0, 61, 120, 1, 13)
    art.rect(19, 64, 90, 1, 13)
    art.rect(33, 67, 76, 1, 15)
    for x, y, w, h in [(2, 37, 15, 12), (16, 41, 8, 8), (108, 37, 10, 12), (97, 40, 12, 9)]:
        art.rect(x, y, w, h, 10)
        art.rect(x - 1, y, w + 2, 2, 9)
        art.rect(x, y + 3, w, 1, 13)
        art.rect(x + w - 4, y + h - 5, 2, 5, 9)
        art.rect(x + 2, y + 5, 2, 2, 15)
    for x, y in [(5, 53), (114, 55), (93, 47)]:
        art.rect(x, y - 9, 2, 10, 9)
        art.rect(x - 3, y - 6, 1, 4, 9)
        art.rect(x - 2, y - 3, 7, 1, 9)
        art.rect(x + 4, y - 7, 1, 5, 9)
    art.rect(27, 33, 1, 16, 9)
    art.rect(24, 35, 7, 1, 9)
    art.rect(105, 29, 1, 12, 9)
    art.rect(102, 30, 7, 1, 9)
    for x in range(27, 106):
        art.dot(x, 35 + round(5 * ((x - 27) / 78) - 10 * ((x - 27) / 78) ** 2), 7)
    dust = Random(58)
    for _ in range(90):
        x, y = dust.randrange(120), dust.randrange(49, 68)
        art.rect(x, y, 1 if y < 56 else 2, 1, dust.choice((11, 13, 15)))
    return art


def gunslinger(pose, outlaw=False):
    art = Art(32, 38)
    dip = 1 if pose == "breathe" else 0
    recoil = -2 if pose == "hit" else 0
    x = recoil
    y = dip
    # Layer the boot silhouettes, coat, gun arm, face and hat from back to front.
    art.poly([(9, 24), (22, 24), (21, 33), (23, 35), (23, 37), (15, 37),
              (15, 31), (13, 34), (12, 37), (5, 37), (5, 35), (8, 31)], 1)
    art.poly([(10, 26), (21, 26), (20, 33), (16, 34), (15, 30),
              (12, 34), (8, 33)], 12)
    art.rect(6, 35, 6, 1, 13)
    art.rect(16, 35, 6, 1, 13)
    art.poly([(9+x, 13+y), (18+x, 12+y), (23+x, 18+y), (21+x, 23+y),
              (23+x, 29), (18+x, 31), (15+x, 27), (11+x, 31),
              (6+x, 29), (8+x, 22+y), (7+x, 19+y)], 1)
    art.poly([(10+x, 14+y), (17+x, 14+y), (21+x, 18+y), (19+x, 23+y),
              (21+x, 28), (18+x, 29), (15+x, 26), (11+x, 29), (8+x, 28), (9+x, 20+y)], 3)
    art.poly([(10+x, 14+y), (13+x, 15+y), (12+x, 21+y), (10+x, 25+y),
              (9+x, 27+y), (9+x, 20+y)], 4)
    art.poly([(16+x, 16+y), (20+x, 17+y), (19+x, 23+y), (21+x, 28),
              (18+x, 29), (15+x, 26)], 2)
    art.rect(13+x, 23+y, 7, 2, 1)
    art.rect(16+x, 23+y, 2, 1, 6)
    art.poly([(10+x, 6+y), (18+x, 6+y), (20+x, 11+y), (18+x, 15+y),
              (13+x, 15+y), (10+x, 12+y)], 1)
    art.poly([(11+x, 8+y), (19+x, 8+y), (19+x, 11+y), (17+x, 13+y),
              (13+x, 13+y), (11+x, 11+y)], 7)
    art.rect(12+x, 11+y, 5, 2, 8)
    art.dot(18+x, 10+y, 1)
    art.poly([(11+x, 13+y), (18+x, 12+y), (20+x, 14+y), (16+x, 15+y),
              (12+x, 16+y)], 9)
    if outlaw:
        art.poly([(4+x, 7+y), (8+x, 5+y), (10+x, 1+y), (18+x, 1+y),
                  (20+x, 5+y), (24+x, 7+y), (20+x, 9+y), (9+x, 9+y)], 1)
        art.rect(10+x, 2+y, 8, 4, 5)
        art.rect(9+x, 5+y, 11, 1, 6)
        art.rect(6+x, 7+y, 16, 1, 5)
    else:
        art.poly([(7+x, 6+y), (10+x, 5+y), (11+x, 2+y), (14+x, 1+y),
                  (16+x, 3+y), (19+x, 2+y), (20+x, 6+y), (23+x, 7+y),
                  (20+x, 9+y), (9+x, 9+y)], 1)
        art.poly([(11+x, 4+y), (13+x, 2+y), (16+x, 4+y), (18+x, 3+y),
                  (19+x, 7+y), (10+x, 7+y)], 5)
        art.rect(10+x, 6+y, 10, 1, 6)
        art.rect(8+x, 7+y, 12, 1, 6)
    if pose in ("fire", "aim"):
        art.poly([(16, 15), (22, 16), (27, 15), (28, 18), (23, 20), (18, 20)], 1)
        art.rect(18, 16, 7, 2, 4)
        art.rect(24, 16, 3, 2, 7)
        art.rect(25, 14, 5, 2, 10)
        art.rect(26, 14, 4, 1, 11)
        if pose == "fire":
            art.dot(29, 12, 14)
            art.rect(30, 13, 1, 4, 14)
            art.rect(29, 14, 3, 2, 15)
            art.dot(31, 17, 14)
    elif pose == "hit":
        art.rect(18, 17, 5, 1, 14)
        art.dot(22, 16, 15)
        art.dot(24, 19, 14)
    else:
        art.rect(18+x, 18+y, 4, 6, 1)
        art.rect(19+x, 18+y, 2, 4, 4)
        art.rect(19+x, 23+y, 2, 2, 7)
        art.rect(20+x, 25+y, 2, 3, 10)
    if pose not in ("tumble", "down"):
        return art
    from math import cos, radians, sin
    angle = radians(-45 if pose == "tumble" else -82)
    rotated = Art(32, 38)
    for dy in range(38):
        for dx in range(32):
            tx, ty = dx - 27, dy - 35
            sx = round(tx * cos(angle) + ty * sin(angle) + 16)
            sy = round(-tx * sin(angle) + ty * cos(angle) + 35)
            if 0 <= sx < 32 and 0 <= sy < 38:
                rotated.dot(dx, dy, art.pixels[sy * 32 + sx])
    return rotated


def rgb565(value):
    red, green, blue = bytes.fromhex(value)
    return ((red >> 3) << 11) | ((green >> 2) << 5) | (blue >> 3)


def array(values, columns):
    return "\n".join("    " + ", ".join(values[i:i + columns]) + "," for i in range(0, len(values), columns))


def main():
    path = Path(__file__).resolve().parents[1] / "main/assets/quickdraw_art.inc"
    with path.open("w", encoding="ascii", newline="\n") as out:
        print("/* Generated from tools/draw_quickdraw.py. Original TinyPC pixel artwork. */", file=out)
        for name, palette in [("landscape", LANDSCAPE), ("player", PLAYER), ("practice", PRACTICE), ("outlaw", OUTLAW)]:
            print(f"static const uint16_t {name}_palette[16] = {{", file=out)
            print(array([f"0x{rgb565(color):04x}" for color in palette], 8), file=out)
            print("};", file=out)
        print("static const uint8_t landscape_pixels[] = {", file=out)
        print(array([f"0x{byte:02x}" for byte in landscape().packed()], 20), file=out)
        print("};", file=out)
        for name, outlaw in [("standard", False), ("outlaw", True)]:
            print(f"static const uint8_t {name}_frames[][608] = {{", file=out)
            for pose in ("idle", "breathe", "aim", "fire", "hit", "tumble", "down"):
                print(f"{{ /* {pose} */", file=out)
                print(array([f"0x{byte:02x}" for byte in gunslinger(pose, outlaw).packed()], 20), file=out)
                print("},", file=out)
            print("};", file=out)


if __name__ == "__main__":
    main()
