#define CHESS_NO_EXCEPTIONS
#include "vendor/chess.hpp"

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
constexpr uint16_t background = 0x1083;
constexpr uint16_t text = 0xffde;
constexpr uint16_t wood_light = 0xe6b7;
constexpr uint16_t wood_dark = 0x9bd0;
constexpr uint16_t legal_square = 0x8671;
constexpr uint16_t focus_square = 0xff22;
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

void caption(int y, const char *message)
{
    ESP_ERROR_CHECK(display_text(139, y, message, text, background));
}

void draw_board(const Game &state)
{
    for (int square = 0; square < 64; ++square) {
        int x = 4 + (square % 8) * 16;
        int y = 4 + (7 - square / 8) * 16;
        uint16_t tile = ((square % 8) + (square / 8)) % 2 ? wood_light : wood_dark;
        if (state.page == Page::target && (state.squares & (uint64_t{1} << square))) {
            tile = legal_square;
        }
        if ((state.page == Page::piece || state.page == Page::target || state.page == Page::promotion) &&
            (square == state.focus || square == state.source)) {
            tile = focus_square;
        }
        ESP_ERROR_CHECK(display_fill(x, y, 16, 16, tile));
        const auto piece = state.board.at(Square(square));
        if (piece != chess::Piece::NONE) {
            char label[] = {static_cast<std::string_view>(piece)[0], '\0'};
            ESP_ERROR_CHECK(display_text(x + 5, y + 4, label, 0, tile));
        }
    }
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
    ESP_ERROR_CHECK(display_fill(0, 0, 240, 135, background));
    if (!game) {
        caption(25, "Low memory");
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
        ESP_ERROR_CHECK(display_text_scaled(8, 6, "Chess", 2, text, background));
        for (unsigned item = 0; item < std::size(modes); ++item) {
            auto color = item == state.menu ? legal_square : background;
            ESP_ERROR_CHECK(display_fill(8, 30 + item * 19, 224, 16, color));
            ESP_ERROR_CHECK(display_text(13, 34 + item * 19, modes[item], item == state.menu ? 0 : text, color));
        }
        ESP_ERROR_CHECK(display_text(8, 118, state.notice ? state.notice : "L: down   R: up   Hold: open", text, background));
        return;
    }
    draw_board(state);
    caption(11, "Chess");
    caption(29, state.board.sideToMove() == Color::WHITE ? "White to move" : "Black to move");
    switch (state.page) {
    case Page::piece:
        caption(47, "Choose piece");
        break;
    case Page::target:
        caption(47, "Choose target");
        break;
    case Page::promotion: {
        static const char *const labels[] = {"Queen", "Rook", "Bishop", "Knight"};
        caption(47, labels[state.promotion]);
        caption(61, "Promotion choice");
        break;
    }
    case Page::thinking:
        caption(47, "CPU thinking");
        break;
    case Page::finished:
        caption(47, state.notice ? "Round ended" : !state.legal.empty() ? "Draw" : state.board.inCheck() ? "Checkmate" : "Stalemate");
        break;
    case Page::menu:
        break;
    }
    if (state.notice) {
        caption(78, state.notice);
    }
    caption(104, "L/R: move");
    caption(116, "Hold: select");
    caption(127, "Both: back");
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
