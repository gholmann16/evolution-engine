#include "tictactoe_common.hpp"

// 1 v 1 tic tac toe, self-play against the hall of fame, scored by hof_score(): a tie costs half a loss
class Tic_Off : public Test {
    public:
        int output_bytes() const override { return 1; }
        bool plays_hall() const override { return true; }

        Showcase showcase(const void * first, const void * second) const override {
            return toe_showcase(first, second);
        }

        uint64_t fingerprint(const void * code) const override {
            return toe_fingerprint(code);
        }

        void score_into(Program & child) const override {
            child.games = hof_record(child.code);
            child.score = hof_score(child.games, child.code, TOE_MAX_MOVES);
        }

        void score_batch(Program * children, size_t n) const override {
            if (!State::engine->batches())
                return Test::score_batch(children, n);
            BatchPlay play;
            std::vector<GameRecord> records = hof_record_batch(children, n, play);
            for (size_t c = 0; c < n; c++) {
                children[c].games = records[c];
                children[c].score = hof_score(records[c], children[c].code, TOE_MAX_MOVES);
            }
        }

        size_t score(const void * code) const override {
            return hof_score(hof_record(code), code, TOE_MAX_MOVES);
        }

        void hall_changed(const void * added, const void * removed, Program * survivors, size_t n) const override {
            swap_famer(added, removed, survivors, n, toe_pair);
            for (size_t i = 0; i < n; i++)
                survivors[i].score = hof_score(survivors[i].games, survivors[i].code, TOE_MAX_MOVES);
        }

        std::string display(const void * code) const override {
            return record_str(hof_record(code));
        }
};
