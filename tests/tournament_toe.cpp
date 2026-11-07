#include "tictactoe_common.hpp"

// Tic_Off's hall-of-fame self-play plus TicTacToe's exhaustive search --
// the hall of fame gets it off the ground, the exhaustive half pushes it
// toward a genuinely perfect program. total_famers=100 -> 200 + 1329 = 1529 games.
class Tournament_Toe : public Test {
    public:
        int output_bytes() const override { return 1; }

        void score_batch(Program * children, size_t n) const override {
            if (!State::engine->batches())
                return Test::score_batch(children, n);
            BatchPlay play;
            std::vector<int> wins = hof_wins_batch(children, n, play);
            std::vector<size_t> lost, runtime;
            exhaustive_batch(children, n, play, lost, runtime);
            for (size_t c = 0; c < n; c++) {
                int hof = (int)(State::total_famers * 2) - wins[c];
                children[c].score = runtime[c] >= State::max_runtime ? State::max_runtime * 50
                    : (hof + lost[c]) * 10000 + runtime[c] + State::engine->size(children[c].code) * 10;
            }
        }

        size_t score(const void * code) const override {
            int hof = hof_cost(code);

            alignas(256) char output[256] = {0};
            alignas(256) char board[256] = "         ";
            alignas(256) char board2[256] = "         ";
            Search search;
            State::engine->load(code);
            first_turn_x(search, board, output);
            size_t lost = place(board, output[0], 'X') ? 384 : exhaustive_play(search, board, output, 8, 'X', 'O');
            lost += exhaustive_play(search, board2, output, 9, 'O', 'X');

            if (search.runtime >= State::max_runtime)
                return State::max_runtime * 50;
            return (hof + lost) * 10000 + search.runtime + State::engine->size(code) * 10;
        }

        std::string display(const void * code) const override {
            int wins = hof_wins(code);

            alignas(256) char output[256] = {0};
            alignas(256) char board[256] = "         ";
            alignas(256) char board2[256] = "         ";
            Search search;
            State::engine->load(code);
            first_turn_x(search, board, output);
            if (!place(board, output[0], 'X'))
                exhaustive_play(search, board, output, 8, 'X', 'O');
            exhaustive_play(search, board2, output, 9, 'O', 'X');

            wins += search.wins;
            size_t total_games = State::total_famers * 2 + 1329;
            return std::to_string(wins) + "/" + std::to_string(total_games) + " games won";
        }
};
