#define CHESS_NO_EXCEPTIONS
#include "vendor/chess.hpp"
#include "assets/chess_pieces.h"

#include <array>
#include <atomic>
#include <cstdio>
#include <new>
#include <optional>
#include <vector>

extern "C" {
#include "chess_app.h"
#include "button_events.h"
#include "display.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "storage.h"
#include "ui.h"
}

namespace {
using chess::Board;
using chess::Color;
using chess::Move;
using chess::Movelist;
using chess::PieceType;
using chess::Square;

constexpr const char *TAG = "chess";
constexpr const char *save_name = "chess-game.v1";
constexpr int mate_score = 12000;
constexpr unsigned tile_size = 16;
constexpr int board_x = 3;
constexpr int board_y = 3;
constexpr int side_x = 140;
constexpr int side_width = 96;
constexpr uint8_t legal_dot = 0x10;
constexpr uint8_t focus_border = 0x20;
constexpr uint8_t source_border = 0x40;
constexpr uint8_t check_border = 0x80;
constexpr uint16_t wood_light = 0xded7;
constexpr uint16_t wood_dark = 0x74cf;
constexpr uint16_t focus_square = 0xfec5;
constexpr uint16_t check_square = 0xfb0c;
constexpr std::array<int, 6> values = {100, 320, 330, 500, 900, 0};
constexpr const char *modes[] = {"Resume saved game", "New vs CPU - easy", "New vs CPU - normal", "New local game"};

enum class Page { menu, piece, target, promotion, thinking, finished };
enum class Mode : uint16_t { easy = 1, normal, local };

struct Game {
    Board board;
    Movelist legal;
    std::vector<uint16_t> record;
    std::optional<Board> search_board;
    std::atomic<bool> stop{false};
    std::atomic<uint32_t> reply{Move::NO_MOVE};
    TaskHandle_t worker = nullptr;
    StaticSemaphore_t stopped_storage;
    SemaphoreHandle_t stopped = nullptr;
    uint64_t squares = 0;
    unsigned menu = 0;
    unsigned promotion = 0;
    int focus = 0;
    int source = -1;
    Mode mode = Mode::easy;
    Page page = Page::menu;
    const char *notice = nullptr;
    std::array<uint8_t, 64> painted_tiles{};
    bool board_painted = false;
    Page painted_page = Page::menu;
    size_t painted_moves = 0;
    unsigned painted_promotion = 0;
    int painted_focus = -1;
    const char *painted_notice = nullptr;
};

Game *game;

int evaluate(const Board &board)
{
    int score = 0;
    for (unsigned index = 0; index < values.size(); ++index) {
        auto piece = static_cast<PieceType::underlying>(index);
        score += values[index] * (board.pieces(piece, board.sideToMove()).count() -
                                  board.pieces(piece, ~board.sideToMove()).count());
    }
    return score;
}

bool automatic_draw(const Board &board)
{
    return board.isInsufficientMaterial() || board.halfMoveClock() >= 150 || board.isRepetition(4);
}

struct Search {
    int64_t deadline;
    const std::atomic<bool> &stop;
    bool incomplete = false;
};

int negamax(Board &board, int depth, int alpha, int beta, Search &search)
{
    if (search.stop.load(std::memory_order_relaxed) || esp_timer_get_time() >= search.deadline) {
        search.incomplete = true;
        return 0;
    }
    Movelist moves;
    chess::movegen::legalmoves(moves, board);
    if (moves.empty()) {
        return board.inCheck() ? -mate_score - depth : 0;
    }
    if (automatic_draw(board)) {
        return 0;
    }
    if (depth == 0) {
        return evaluate(board);
    }
    int best = -mate_score - 16;
    for (Move move : moves) {
        board.makeMove(move);
        int score = -negamax(board, depth - 1, -beta, -alpha, search);
        board.unmakeMove(move);
        if (search.incomplete) {
            return 0;
        }
        best = std::max(best, score);
        alpha = std::max(alpha, score);
        if (alpha >= beta) {
            break;
        }
    }
    return best;
}

Move choose_move(Board &board, Mode mode, const std::atomic<bool> &stop)
{
    Movelist moves;
    chess::movegen::legalmoves(moves, board);
    if (moves.empty()) {
        return Move::NO_MOVE;
    }
    Move selected = moves.front();
    Search search{esp_timer_get_time() + (mode == Mode::easy ? 140000 : 400000), stop};
    for (int depth = 1; depth <= (mode == Mode::easy ? 2 : 3); ++depth) {
        int alpha = -mate_score - 16;
        Move current = selected;
        for (Move move : moves) {
            board.makeMove(move);
            int score = -negamax(board, depth - 1, -mate_score - 16, -alpha, search);
            board.unmakeMove(move);
            if (search.incomplete) {
                return selected;
            }
            if (score > alpha) {
                alpha = score;
                current = move;
            }
        }
        selected = current;
    }
    return selected;
}

void run_ai(void *context)
{
    auto &state = *static_cast<Game *>(context);
    for (;;) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        if (state.stop.load(std::memory_order_acquire)) {
            break;
        }
        const auto start = esp_timer_get_time();
        const Mode mode = state.mode;
        Move move = choose_move(*state.search_board, mode, state.stop);
        if (state.stop.load(std::memory_order_acquire)) {
            break;
        }
        state.reply.store(move.move(), std::memory_order_release);
        ESP_LOGI(TAG, "AI_READY us=%lld stack_free=%u", static_cast<long long>(esp_timer_get_time() - start),
                 static_cast<unsigned>(uxTaskGetStackHighWaterMark(nullptr)));
        while (!state.stop.load(std::memory_order_acquire) && !button_events_notify_app()) {
            vTaskDelay(pdMS_TO_TICKS(5));
        }
    }
    xSemaphoreGive(state.stopped);
    vTaskDelete(nullptr);
}

int display_target(Move move)
{
    const int from = move.from().index();
    const int to = move.to().index();
    return move.typeOf() == Move::CASTLING ? (from & ~7) + (to > from ? 6 : 2) : to;
}

int first_square(uint64_t squares)
{
    for (int row = 0; row < 64; ++row) {
        if (squares & (uint64_t{1} << (row ^ 56))) {
            return row ^ 56;
        }
    }
    return 0;
}

void collect_squares(Game &state, bool targets)
{
    state.squares = 0;
    for (Move move : state.legal) {
        if (!targets || move.from().index() == state.source) {
            int square = targets ? display_target(move) : move.from().index();
            state.squares |= uint64_t{1} << square;
        }
    }
    state.focus = first_square(state.squares);
}

void new_turn(Game &state)
{
    chess::movegen::legalmoves(state.legal, state.board);
    state.source = -1;
    state.notice = nullptr;
    if (state.legal.empty() || automatic_draw(state.board)) {
        state.page = Page::finished;
        return;
    }
    if (state.mode != Mode::local && state.board.sideToMove() == Color::BLACK) {
        if (!state.worker && xTaskCreate(run_ai, "chess-ai", 7168, &state, tskIDLE_PRIORITY + 1, &state.worker) != pdPASS) {
            state.notice = "CPU unavailable";
            state.page = Page::finished;
            return;
        }
        state.search_board = state.board;
        state.page = Page::thinking;
        xTaskNotifyGive(state.worker);
        return;
    }
    state.page = Page::piece;
    collect_squares(state, false);
}

void play(Game &state, Move move)
{
    assert(state.board.isLegal(move));
    state.board.makeMove(move);
    state.record.push_back(move.move());
    auto saved = storage_replace(save_name, state.record.data(), state.record.size() * sizeof(uint16_t));
    ESP_LOGI(TAG, "MOVE count=%u storage=%s", static_cast<unsigned>(state.record.size() - 1), esp_err_to_name(saved));
    new_turn(state);
    if (saved != ESP_OK) {
        state.notice = "Save unavailable";
    }
}

bool resume(Game &state)
{
    size_t size;
    if (storage_file_size(save_name, &size) != ESP_OK || size < 2 || size > 36000 || size % 2 != 0) {
        return false;
    }
    std::vector<uint16_t> saved(size / 2);
    size_t bytes;
    if (storage_read(save_name, saved.data(), size, &bytes) != ESP_OK || bytes != size || saved[0] < 1 || saved[0] > 3) {
        return false;
    }
    Board restored;
    for (size_t index = 1; index < saved.size(); ++index) {
        Move move(saved[index]);
        Movelist legal;
        chess::movegen::legalmoves(legal, restored);
        if (std::find(legal.begin(), legal.end(), move) == legal.end() || automatic_draw(restored)) {
            return false;
        }
        restored.makeMove(move);
    }
    state.mode = static_cast<Mode>(saved[0]);
    state.record = std::move(saved);
    state.board = std::move(restored);
    return true;
}

void caption(int y, const char *message, uint16_t ink = UI_TEXT)
{
    ui_line(side_x, y, side_width, ui_tr(message), ink, UI_BG);
}

void focus_caption(Game &state)
{
    char location[8] = {
        static_cast<char>('A' + state.focus % 8), static_cast<char>('1' + state.focus / 8), '\0',
    };
    if (state.page == Page::target) {
        location[5] = location[0];
        location[6] = location[1];
        location[0] = 'A' + state.source % 8;
        location[1] = '1' + state.source / 8;
        location[2] = ' ';
        location[3] = '>';
        location[4] = ' ';
    }
    caption(99, location, focus_square);
    state.painted_focus = state.focus;
}

char piece_ink(int type, int x, int y)
{
    return x >= 1 && x <= 14 && y >= 1 && y <= 14 ? chess_pieces[type][y - 1][x - 1] : '.';
}

uint16_t tile_pixel(uint16_t paper, uint8_t appearance, int x, int y)
{
    const int piece = appearance & 0x0f;
    const bool occupied = piece != static_cast<int>(chess::Piece::NONE);
    int edge = std::min(std::min(x, 15 - x), std::min(y, 15 - y));
    if (edge < 2) {
        if (appearance & focus_border) {
            return edge == 0 ? 0x10a2 : focus_square;
        }
        if (appearance & source_border) {
            return edge == 0 ? 0x10a2 : UI_ACCENT;
        }
        if (appearance & check_border) {
            return check_square;
        }
    }
    if (appearance & focus_border) {
        paper = 0x9a87;
    } else if (appearance & source_border) {
        paper = 0x4c0d;
    }
    if (appearance & legal_dot) {
        const int dx = x - (occupied ? 12 : 7);
        const int dy = y - (occupied ? 3 : 7);
        const int distance = dx * dx + dy * dy;
        if (distance <= 5) {
            return distance <= 2 ? 0xfff3 : 0x1225;
        }
    }
    if (!occupied) {
        return paper;
    }
    const int type = piece % 6;
    const bool black = piece >= 6;
    switch (piece_ink(type, x, y)) {
    case '#': return black ? 0x21aa : 0xeee0;
    case '+': return black ? 0x6433 : 0xffff;
    case '=': return black ? 0x1126 : 0xc4ef;
    default:
        if (piece_ink(type, x - 1, y) != '.' || piece_ink(type, x + 1, y) != '.' ||
            piece_ink(type, x, y - 1) != '.' || piece_ink(type, x, y + 1) != '.') {
            return black ? 0x0c21 : 0x6288;
        }
        return paper;
    }
}

void draw_tile(int screen_x, int screen_y, uint16_t paper, uint8_t appearance)
{
    uint16_t pixels[tile_size * tile_size];
    for (int y = 0; y < 16; ++y) {
        for (int x = 0; x < 16; ++x) {
            pixels[y * tile_size + x] = tile_pixel(paper, appearance, x, y);
        }
    }
    ESP_ERROR_CHECK(display_image(screen_x, screen_y, tile_size, tile_size, pixels));
}

uint16_t tile_paper(int file, int rank)
{
    return (file + rank) % 2 ? wood_light : wood_dark;
}

void draw_board_row(void *context, int screen_x, int screen_y, int width, uint16_t *pixels)
{
    const auto &tiles = static_cast<const Game *>(context)->painted_tiles;
    const int y = screen_y - board_y;
    const int rank = 7 - y / 16;
    for (int col = 0; col < width; ++col) {
        const int x = screen_x - board_x + col;
        const int file = x / 16;
        pixels[col] = tile_pixel(tile_paper(file, rank), tiles[rank * 8 + file], x % 16, y % 16);
    }
}

void draw_board(Game &state)
{
    const bool choosing = state.page == Page::piece || state.page == Page::target || state.page == Page::promotion;
    const bool destinations = state.page == Page::target || state.page == Page::promotion;
    const int checked = state.board.inCheck() ? state.board.kingSq(state.board.sideToMove()).index() : -1;
#if CONFIG_TINYPC_PLATFORM_TESTS
    unsigned count = 0;
    int64_t started = esp_timer_get_time();
#endif
    for (int square = 0; square < 64; ++square) {
        auto appearance = static_cast<uint8_t>(static_cast<int>(state.board.at(Square(square))));
        if (destinations && (state.squares & (uint64_t{1} << square))) {
            appearance |= legal_dot;
        }
        if (choosing && square == state.focus) {
            appearance |= focus_border;
        }
        if (destinations && square == state.source) {
            appearance |= source_border;
        }
        if (square == checked) {
            appearance |= check_border;
        }
        if (!state.board_painted || appearance != state.painted_tiles[square]) {
            if (state.board_painted) {
                const int file = square % 8, rank = square / 8;
                draw_tile(board_x + file * 16, board_y + (7 - rank) * 16, tile_paper(file, rank), appearance);
            }
            state.painted_tiles[square] = appearance;
#if CONFIG_TINYPC_PLATFORM_TESTS
            ++count;
#endif
        }
    }
    if (!state.board_painted) {
        ESP_ERROR_CHECK(display_draw_rows(board_x, board_y, 128, 128, draw_board_row, &state));
    }
    state.board_painted = true;
#if CONFIG_TINYPC_PLATFORM_TESTS
    if (count) {
        ESP_LOGI(TAG, "BOARD_TILES count=%u us=%lld", count, static_cast<long long>(esp_timer_get_time() - started));
    }
#endif
}

chess::PieceType promotion_type(unsigned choice)
{
    static constexpr PieceType order[] = {PieceType::QUEEN, PieceType::ROOK, PieceType::BISHOP, PieceType::KNIGHT};
    return order[choice];
}

void confirm_square(Game &state)
{
    if (state.page == Page::piece) {
        state.source = state.focus;
        state.page = Page::target;
        collect_squares(state, true);
        return;
    }
    for (Move move : state.legal) {
        if (move.from().index() != state.source || display_target(move) != state.focus) {
            continue;
        }
        if (state.page == Page::target && move.typeOf() == Move::PROMOTION) {
            state.page = Page::promotion;
            state.promotion = 0;
            return;
        }
        if (state.page != Page::promotion || move.promotionType() == promotion_type(state.promotion)) {
            play(state, move);
            return;
        }
    }
}
}  // namespace

void chess_app_open(void *context)
{
    game = new (std::nothrow) Game();
    if (game) {
        game->stopped = xSemaphoreCreateBinaryStatic(&game->stopped_storage);
    }
}

void chess_app_close(void *context)
{
    if (game && game->worker) {
        game->stop.store(true, std::memory_order_release);
        xTaskNotifyGive(game->worker);
        xSemaphoreTake(game->stopped, portMAX_DELAY);
    }
    delete game;
    game = nullptr;
}

app_action_t chess_app_input(void *context, button_event_t event)
{
    const bool both_tap = event == BUTTON_EVENT_BOTH_TAP;
    if (!game || event == BUTTON_EVENT_BOTH_HOLD) {
        return APP_CLOSE;
    }
    Game &state = *game;
    if (both_tap) {
        if (state.page == Page::target || state.page == Page::promotion) {
            const bool target = state.page == Page::promotion;
            state.page = target ? Page::target : Page::piece;
            collect_squares(state, target);
            return APP_REDRAW;
        }
        return APP_CLOSE;
    }

    const int step = event == BUTTON_EVENT_LEFT_TAP ? 1 : event == BUTTON_EVENT_RIGHT_TAP ? -1 : 0;
    const bool select = event == BUTTON_EVENT_LEFT_HOLD || event == BUTTON_EVENT_RIGHT_HOLD || event == BUTTON_EVENT_LEFT_EXTENDED;
    if (state.page == Page::menu) {
        if (step) {
            state.menu = (state.menu + 4 + step) % 4;
        } else if (select) {
            if (state.menu == 0) {
                if (!resume(state)) {
                    state.notice = "No valid saved game";
                    return APP_REDRAW;
                }
            } else {
                state.mode = static_cast<Mode>(state.menu);
                state.record = {static_cast<uint16_t>(state.mode)};
            }
            new_turn(state);
        }
    } else if (state.page == Page::piece || state.page == Page::target || state.page == Page::promotion) {
        if (select) {
            confirm_square(state);
        } else if (step && state.page == Page::promotion) {
            state.promotion = (state.promotion + 4 + step) % 4;
        } else if (step) {
            int index = state.focus ^ 56;
            do {
                index = (index + 64 + step) % 64;
                state.focus = index ^ 56;
            } while ((state.squares & (uint64_t{1} << state.focus)) == 0);
        }
    } else {
        return APP_KEEP;
    }
    return APP_REDRAW;
}

void chess_app_draw(void *context, bool new_page)
{
    if (!game) {
        ui_clear();
        ui_title("Chess");
        ui_line(UI_MARGIN, 35, 224, ui_tr("Low memory"), UI_ACCENT, UI_BG);
        return;
    }
    Game &state = *game;
    if (state.page == Page::thinking) {
        uint16_t reply = state.reply.exchange(Move::NO_MOVE, std::memory_order_acquire);
        if (reply != Move::NO_MOVE) {
            play(state, Move(reply));
        }
    }
    if (state.page == Page::menu) {
        if (new_page) {
            ui_clear();
            ui_title("Chess");
        }
        for (unsigned item = 0; item < std::size(modes); ++item) {
            ui_row(UI_MARGIN, 27 + item * 21, 224, 20, ui_tr(modes[item]), item == state.menu);
        }
        ui_line(UI_MARGIN, 113, 224, state.notice ? ui_tr(state.notice) : "", UI_ACCENT, UI_BG);
        return;
    }
    const bool first_board = new_page || !state.board_painted;
    if (first_board) {
        ui_clear();
        state.board_painted = false;
    }
    draw_board(state);
    const bool show_focus = state.page == Page::piece || state.page == Page::target;
    if (!first_board && state.page == state.painted_page && state.record.size() == state.painted_moves &&
        state.promotion == state.painted_promotion && state.notice == state.painted_notice) {
        if (show_focus && state.focus != state.painted_focus) {
            focus_caption(state);
        }
        return;
    }
    state.painted_page = state.page;
    state.painted_moves = state.record.size();
    state.painted_promotion = state.promotion;
    state.painted_notice = state.notice;
    state.painted_focus = -1;
    ESP_ERROR_CHECK(display_fill(side_x, 0, side_width, 135, UI_BG));

    const bool white = state.board.sideToMove() == Color::WHITE;
    const bool checked = state.board.inCheck();
    if (state.page == Page::finished && state.legal.empty()) {
        caption(10, checked ? "Checkmate" : "Stalemate", UI_ACCENT);
        caption(32, checked ? (white ? "Black wins" : "White wins") : "Draw");
    } else if (state.page == Page::finished && automatic_draw(state.board)) {
        caption(10, "Draw", UI_ACCENT);
        caption(32, state.board.isInsufficientMaterial() ? "Material" :
                     state.board.halfMoveClock() >= 150 ? "75 moves" : "Repetition");
    } else {
        caption(10, white ? "White turn" : "Black turn");
        if (checked) {
            caption(32, "Check", check_square);
        } else if (state.page == Page::thinking) {
            caption(32, "CPU thinking", UI_ACCENT);
        }
    }
    caption(55, state.mode == Mode::easy ? "CPU Easy" : state.mode == Mode::normal ? "CPU Normal" : "Local 2P", UI_MUTED);
    if (state.page == Page::promotion) {
        static constexpr const char *pieces[] = {"Queen", "Rook", "Bishop", "Knight"};
        for (unsigned i = 0; i < 4; ++i) {
            auto piece = chess::Piece(promotion_type(i), state.board.sideToMove());
            auto appearance = static_cast<uint8_t>(static_cast<int>(piece));
            if (i == state.promotion) {
                appearance |= focus_border;
            }
            draw_tile(side_x + i * 23, 77, UI_PANEL, appearance);
        }
        caption(96, pieces[state.promotion], UI_ACCENT);
    } else {
        char moves[13];
        std::snprintf(moves, sizeof(moves), "Moves %u", static_cast<unsigned>(state.record.size() - 1));
        caption(79, moves, UI_MUTED);
    }
    if (show_focus) {
        focus_caption(state);
    }
    if (state.notice) {
        const char *notice = ui_tr(state.notice);
        ESP_ERROR_CHECK(display_utf8_line(side_x, 116, side_width, &notice, UI_ACCENT, UI_BG));
    }
}

#if CONFIG_TINYPC_PLATFORM_TESTS
static void test_chess(void *context)
{
    Board board;
    Movelist moves;
    chess::movegen::legalmoves(moves, board);
    assert(moves.size() == 20);
    unsigned replies = 0;
    for (Move move : moves) {
        board.makeMove(move);
        Movelist next;
        chess::movegen::legalmoves(next, board);
        replies += next.size();
        board.unmakeMove(move);
    }
    assert(replies == 400);
    Board castles("r3k2r/8/8/8/8/8/8/R3K2R w KQkq - 0 1");
    chess::movegen::legalmoves(moves, castles);
    assert(std::count_if(moves.begin(), moves.end(), [](Move move) { return move.typeOf() == Move::CASTLING; }) == 2);
    Board promotion("6k1/P7/8/8/8/8/8/6K1 w - - 0 1");
    chess::movegen::legalmoves(moves, promotion);
    assert(std::count_if(moves.begin(), moves.end(), [](Move move) { return move.typeOf() == Move::PROMOTION; }) == 4);
    Board ep("4k3/8/8/3pP3/8/8/8/4K3 w - d6 0 2");
    chess::movegen::legalmoves(moves, ep);
    assert(std::count_if(moves.begin(), moves.end(), [](Move move) { return move.typeOf() == Move::ENPASSANT; }) == 1);
    const std::atomic<bool> stop{false};
    assert(board.isLegal(choose_move(board, Mode::easy, stop)));
    ESP_LOGI(TAG, "CHESS_LEGAL_MOVES_AI_PASS");
    xSemaphoreGive(static_cast<SemaphoreHandle_t>(context));
    vTaskDelete(nullptr);
}

void chess_app_test(void)
{
    StaticSemaphore_t completion;
    auto stopped = xSemaphoreCreateBinaryStatic(&completion);
    assert(xTaskCreate(test_chess, "chess-test", 10240, stopped, tskIDLE_PRIORITY + 1, nullptr) == pdPASS);
    xSemaphoreTake(stopped, portMAX_DELAY);
    vSemaphoreDelete(stopped);
}
#endif
