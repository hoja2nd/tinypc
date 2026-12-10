# TinyPC Hangul bitmap

`tiny_hangul.font` contains the modern Hangul syllables U+AC00–U+D7A3 from GNU Unifont 16.0.04. It stores the subset as consecutive 16×16, one-bit glyphs with the most significant bit at the left. The GNU Unifont contributors retain copyright. The extracted bitmap font is distributed under the included SIL Open Font License 1.1.

To reproduce the asset, download `unifont-16.0.04.hex.gz` from the [GNU Unifont release](https://www.unifoundry.com/pub/unifont/unifont-16.0.04/font-builds/) and run `python tools/extract_unifont.py unifont-16.0.04.hex.gz main/assets/tiny_hangul.font`.

## Game artwork

`chess_pieces.h` contains six original silhouettes with a one-pixel margin in each chess tile. The same silhouettes use separate palettes for white and black. `quickdraw_art.inc` contains the original 120×68 landscape and 32×38 character poses packed at four bits per pixel. Rebuild it with `python tools/draw_quickdraw.py`.
