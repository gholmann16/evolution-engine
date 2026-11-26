#pragma once
#include "hall_of_fame.hpp"
#include <cstring>

// 9x9 Go for Board_Off (19x19 is 361 points, more than the 256 input bytes). Input, from the mover's side:
//   [0..80]  point = row * 9 + column: 'X' the mover's stones, 'O' the opponent's, ' ' empty
// Output[0] is the point to play, or 81 to pass. Anything else, an occupied point, suicide, or retaking a ko at once
// (recreating the position from before the opponent's last move) forfeits, like an illegal tic-tac-toe move.
// The game ends after two passes in a row, or at MAX_PLIES, and is scored by area (stones plus surrounded empty
// points) with 7.5 komi for White, so there are no draws
struct Go {
    static constexpr const char * STYLE = "go";
    static constexpr const char * FIRST = "Black";
    static constexpr const char * SECOND = "White";
    static constexpr int N = 9, WIDTH = N, HEIGHT = N, POINTS = N * N, PASS = POINTS, MAX_PLIES = 200, MAX_MOVES = MAX_PLIES / 2, OUTPUT_BYTES = 1;
    static constexpr bool DRAWS_LOSE = false;   // 7.5 komi: there are no draws

    char b[POINTS];        // 'X' Black, 'O' White, ' ' empty
    char before[POINTS];   // the position before the last move, which the mover may not recreate (ko)
    bool black = true;     // side to move
    int passes = 0, ply = 0;

    Go() {
        memset(b, ' ', POINTS);
        memset(before, ' ', POINTS);
    }

    template <class F>
    static void neighbors(int p, F f) {
        int r = p / N, c = p % N;
        if (r > 0) f(p - N);
        if (r < N - 1) f(p + N);
        if (c > 0) f(p - 1);
        if (c < N - 1) f(p + 1);
    }

    // The stones connected to p go into `stones`. Returns whether that group has a liberty
    static bool alive(const char * board, int p, int * stones, int & count) {
        bool seen[POINTS] = {}, liberty = false;
        int stack[POINTS], top = 0;
        char color = board[p];
        count = 0;
        stack[top++] = p;
        seen[p] = true;
        while (top) {
            int q = stack[--top];
            stones[count++] = q;
            neighbors(q, [&](int n) {
                if (board[n] == ' ')
                    liberty = true;
                else if (board[n] == color && !seen[n]) {
                    seen[n] = true;
                    stack[top++] = n;
                }
            });
        }
        return liberty;
    }

    void view(char input[256]) const {
        char mine = black ? 'X' : 'O';
        for (int p = 0; p < POINTS; p++)
            input[p] = b[p] == ' ' ? ' ' : b[p] == mine ? 'X' : 'O';
    }

    static std::string point(int p) { return std::string(1, "ABCDEFGHJ"[p % N]) + std::to_string(N - p / N); }

    // Area score, in half points so komi stays whole: {Black, White}
    void score(int & black_halves, int & white_halves) const {
        int stones[POINTS], count;
        black_halves = white_halves = 0;
        bool seen[POINTS] = {};
        for (int p = 0; p < POINTS; p++) {
            if (b[p] == 'X') black_halves += 2;
            if (b[p] == 'O') white_halves += 2;
            if (b[p] != ' ' || seen[p])
                continue;
            // An empty region (`alive` collects same-colored points, here empty ones) and which colors it touches
            alive(b, p, stones, count);
            bool touches_black = false, touches_white = false;
            for (int i = 0; i < count; i++) {
                seen[stones[i]] = true;
                neighbors(stones[i], [&](int n) {
                    touches_black |= b[n] == 'X';
                    touches_white |= b[n] == 'O';
                });
            }
            if (touches_black && !touches_white) black_halves += 2 * count;
            if (touches_white && !touches_black) white_halves += 2 * count;
        }
        white_halves += 15;   // komi 7.5
    }

    Turn finish(std::string & what, bool mover_black) const {
        int black_halves, white_halves;
        score(black_halves, white_halves);
        auto points = [](int halves) { return std::to_string(halves / 2) + (halves % 2 ? ".5" : ""); };
        what += ", game over: Black " + points(black_halves) + " to White " + points(white_halves);
        bool black_won = black_halves > white_halves;
        return black_won == mover_black ? Turn::Win : Turn::Loss;
    }

    Turn play(const char output[256], std::string & what) {
        unsigned p = (unsigned char)output[0];
        bool mover_black = black;
        char me = black ? 'X' : 'O', them = black ? 'O' : 'X';
        if (p > PASS) {
            what = "played " + std::to_string(p) + ", off the board, and forfeits";
            return Turn::Forfeit;
        }
        if (p == PASS) {
            what = "passes";
            memcpy(before, b, POINTS);
            passes++;
        }
        else {
            if (b[p] != ' ') {
                what = "played " + point(p) + ", an occupied point, and forfeits";
                return Turn::Forfeit;
            }
            char next[POINTS];
            memcpy(next, b, POINTS);
            next[p] = me;
            int stones[POINTS], count, captured = 0;
            neighbors(p, [&](int n) {
                if (next[n] == them && !alive(next, n, stones, count)) {
                    for (int i = 0; i < count; i++)
                        next[stones[i]] = ' ';
                    captured += count;
                }
            });
            if (!alive(next, p, stones, count)) {
                what = "played " + point(p) + ", suicide, and forfeits";
                return Turn::Forfeit;
            }
            if (!memcmp(next, before, POINTS)) {
                what = "played " + point(p) + ", retaking the ko at once, and forfeits";
                return Turn::Forfeit;
            }
            what = "plays " + point(p) + (captured ? ", capturing " + std::to_string(captured) : "");
            memcpy(before, b, POINTS);
            memcpy(b, next, POINTS);
            passes = 0;
        }
        ply++;
        black = !black;
        if (passes >= 2 || ply >= MAX_PLIES) {
            if (passes < 2)
                what += ", move limit";
            return finish(what, mover_black);
        }
        return Turn::Ongoing;
    }

    std::string frame() const { return std::string(b, POINTS); }
};
