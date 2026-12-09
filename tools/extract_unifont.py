"""Extract modern Hangul 16×16 bitmaps from the upstream Unifont HEX archive."""

import argparse
import gzip
from pathlib import Path


def extract(source, destination):
    glyphs = {}
    with gzip.open(source, "rt", encoding="ascii") as font:
        for entry in font:
            code, bitmap = entry.strip().split(":")
            codepoint = int(code, 16)
            if 0xAC00 <= codepoint <= 0xD7A3:
                glyphs[codepoint] = bytes.fromhex(bitmap)
    ordered = [glyphs[codepoint] for codepoint in range(0xAC00, 0xD7A4)]
    if any(len(glyph) != 32 for glyph in ordered):
        raise ValueError("Expected 16×16 Hangul bitmaps")
    destination.write_bytes(b"".join(ordered))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("source", type=Path)
    parser.add_argument("destination", type=Path)
    args = parser.parse_args()
    extract(args.source, args.destination)
