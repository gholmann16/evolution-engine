#include "tictactoe_common.hpp"

// Tic_Off's hall-of-fame self-play (a tie half a loss) plus TicTacToe's exhaustive search --
// the hall of fame gets it off the ground, the exhaustive half pushes it
// toward a genuinely perfect program. total_famers=100 -> 200 + 1329 = 1529 games.
class Tournament_Toe : public Test {
    private:
        // Score with the hall-of-fame games' cost already counted
        static size_t with_search(size_t hof_cost, const void * code) {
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
            return (hof_cost + lost) * 10000 + search.runtime + State::engine->size(code) * 10;
        }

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
            child.score = with_search(record_cost(child.games), child.code);
        }

        void score_batch(Program * children, size_t n) const override {
            if (!State::engine->batches())
                return Test::score_batch(children, n);
            BatchPlay play;
            std::vector<GameRecord> records = hof_record_batch(children, n, play);
            std::vector<size_t> lost, runtime;
            exhaustive_batch(children, n, play, lost, runtime);
            for (size_t c = 0; c < n; c++) {
                children[c].games = records[c];
                children[c].score = runtime[c] >= State::max_runtime ? State::max_runtime * 50
                    : (record_cost(records[c]) + lost[c]) * 10000 + runtime[c] + State::engine->size(children[c].code) * 10;
            }
        }

        size_t score(const void * code) const override {
            return with_search(record_cost(hof_record(code)), code);
        }

        // Only the hall-of-fame part of the score moves; a capped score stays the flat penalty
        void hall_changed(const void * added, const void * removed, Program * survivors, size_t n) const override {
            std::vector<size_t> before(n);
            for (size_t i = 0; i < n; i++)
                before[i] = record_cost(survivors[i].games);
            swap_famer(added, removed, survivors, n, toe_pair);
            for (size_t i = 0; i < n; i++)
                if (survivors[i].score != State::max_runtime * 50)
                    survivors[i].score = survivors[i].score + record_cost(survivors[i].games) * 10000 - before[i] * 10000;
        }

        std::string display(const void * code) const override {
            GameRecord rec = hof_record(code);

            alignas(256) char output[256] = {0};
            alignas(256) char board[256] = "         ";
            alignas(256) char board2[256] = "         ";
            Search search;
            State::engine->load(code);
            first_turn_x(search, board, output);
            if (!place(board, output[0], 'X'))
                exhaustive_play(search, board, output, 8, 'X', 'O');
            exhaustive_play(search, board2, output, 9, 'O', 'X');

            return record_str(rec) + "; " + std::to_string(search.wins) + "/1329 exhaustive games won";
        }
};
