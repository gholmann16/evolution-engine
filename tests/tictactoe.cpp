#include "tictactoe_common.hpp"

class TicTacToe : public Test {
    public:
        int output_bytes() const override { return 1; }

        Showcase showcase(const void * first, const void * second) const override {
            return toe_showcase(first, second);
        }

        uint64_t fingerprint(const void * code) const override {
            return toe_fingerprint(code);
        }

        void score_batch(Program * children, size_t n) const override {
            if (!State::engine->batches())
                return Test::score_batch(children, n);
            BatchPlay play;
            std::vector<size_t> lost, runtime;
            exhaustive_batch(children, n, play, lost, runtime);
            for (size_t c = 0; c < n; c++)
                children[c].score = runtime[c] >= State::max_runtime ? State::max_runtime * 50
                    : lost[c] ? lost[c] * 10000 + runtime[c] + State::engine->size(children[c].code) * 10 : 0;
        }

        size_t score(const void * code) const override {
            alignas(256) char output[256] = {0};
            alignas(256) char board[256] = "         ";
            alignas(256) char board2[256] = "         ";

            Search search;
            State::engine->load(code);
            first_turn_x(search, board, output);
            size_t lost = place(board, output[0], 'X') ? 384 : exhaustive_play(search, board, output, 8, 'X', 'O');
            lost += exhaustive_play(search, board2, output, 9, 'O', 'X');

            if (State::verbose)
                printf("(%zu)\t", lost);
            if (search.runtime >= State::max_runtime)
                return State::max_runtime * 50;
            else if (lost)
                return lost * 10000 + search.runtime + State::engine->size(code) * 10;
            else
                return 0;
        }

        std::string display(const void * code) const override {
            alignas(256) char output[256] = {0};
            alignas(256) char board[256] = "         ";
            alignas(256) char board2[256] = "         ";

            Search search;
            State::engine->load(code);
            first_turn_x(search, board, output);
            if (!place(board, output[0], 'X'))
                exhaustive_play(search, board, output, 8, 'X', 'O');
            exhaustive_play(search, board2, output, 9, 'O', 'X');

            return std::to_string(search.wins) + "/1329 games won";
        }
};
