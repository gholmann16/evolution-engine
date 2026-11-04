#include "tictactoe_common.hpp"

// 1 v 1 tic tac toe, self-play against the hall of fame
class Tic_Off : public Test {
    public:
        int output_bytes() const override { return 1; }

        void score_batch(Program * children, size_t n) const override {
            if (!State::engine->batches())
                return Test::score_batch(children, n);
            BatchPlay play;
            std::vector<int> wins = hof_wins_batch(children, n, play);
            for (size_t c = 0; c < n; c++)
                children[c].score = 50 * ((int)(State::total_famers * 2) - wins[c]) + State::engine->size(children[c].code);
        }

        size_t score(const void * code) const override {
            return 50 * hof_cost(code) + State::engine->size(code);
        }

        std::string display(const void * code) const override {
            int wins = hof_wins(code);
            return std::to_string(wins) + "/" + std::to_string(State::total_famers * 2) + " games won";
        }
};
