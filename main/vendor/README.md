# Chess rules library

`chess.hpp` is the single-header [Disservin chess-library](https://github.com/Disservin/chess-library) at revision `e6ef6b7a54a38534864f4cdafe8354162cd3e23e`. Its MIT license is in `chess-library.LICENSE`. TinyPC uses the library for positions and legal moves. The on-device search, UI and storage are in `chess_app.cpp`.

TinyPC computes sliding attacks and line masks on demand. It reuses the library's ray generator and mask formulas to avoid allocating the upstream tables on ESP32.
