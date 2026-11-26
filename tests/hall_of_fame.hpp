#pragma once
#include <state.hpp>
#include "fingerprint.hpp"
#include <algorithm>
#include <cstdint>
#include <cstring>
#include <string>
#include <unordered_map>
#include <vector>

// How a game went, for one side. A forfeit is losing to your own illegal move (or the runtime cap), which is worse
// than being beaten: a genome should always play on rather than give up
enum class Outcome { Win, Tie, Loss, Forfeit };

// The other side's outcome. Whoever plays a forfeiting opponent wins; a win could have been either kind of loss, so
// that direction is a plain loss
inline Outcome other_side(Outcome o) {
    return o == Outcome::Win ? Outcome::Loss : o == Outcome::Tie ? Outcome::Tie : Outcome::Win;
}

// What a game costs whoever played it: a tie is half a loss, a forfeit costs more than a loss
inline int game_cost(Outcome o) {
    return o == Outcome::Win ? 0 : o == Outcome::Tie ? 1 : o == Outcome::Loss ? 2 : 3;
}

// One game: how it went for each side, and how many legal moves each side made. Usually it's set from the side that
// made the last move (set()), but a game can also be lost by both: a chess draw, under Chess::DRAWS_LOSE
struct GameResult {
    Outcome first = Outcome::Tie, second = Outcome::Tie;
    uint32_t first_moves = 0, second_moves = 0;

    // The game ended on a move by the first player (or not), going `mover` for whoever made it. Set from the mover's side,
    // since a forfeit only shows from there: the other side just sees a win
    void set(bool first_moved, Outcome mover) {
        (first_moved ? first : second) = mover;
        (first_moved ? second : first) = other_side(mover);
    }
};

// GameRecord (state.hpp) bookkeeping
inline void add_game(GameRecord & r, Outcome o, uint32_t moves) {
    (o == Outcome::Win ? r.won : o == Outcome::Tie ? r.tied : o == Outcome::Loss ? r.lost : r.forfeited)++;
    r.moves += moves;
}
inline GameRecord & operator+=(GameRecord & a, const GameRecord & b) {
    a.won += b.won, a.tied += b.tied, a.lost += b.lost, a.forfeited += b.forfeited, a.moves += b.moves;
    return a;
}
// Only ever takes back games that were added, so nothing goes below 0
inline GameRecord & operator-=(GameRecord & a, const GameRecord & b) {
    a.won -= b.won, a.tied -= b.tied, a.lost -= b.lost, a.forfeited -= b.forfeited, a.moves -= b.moves;
    return a;
}
inline size_t games_in(const GameRecord & r) { return (size_t)r.won + r.tied + r.lost + r.forfeited; }
inline size_t record_cost(const GameRecord & r) {
    return r.tied * (size_t)game_cost(Outcome::Tie) + r.lost * (size_t)game_cost(Outcome::Loss) + r.forfeited * (size_t)game_cost(Outcome::Forfeit);
}
inline std::string record_str(const GameRecord & r) {
    return std::to_string(r.won) + " won, " + std::to_string(r.tied) + " tied, " + std::to_string(r.lost) + " lost, " +
           std::to_string(r.forfeited) + " forfeited of " + std::to_string(games_in(r)) + " games against the hall of fame, " +
           std::to_string(r.moves) + " legal moves";
}

// Every hall-of-fame test's score, in three tiers: game cost (a tie half a loss), then how far short of the most legal
// moves it could have made it fell (staying legal longer, the first thing a genome learns in chess or Go), then size.
// Each tier outweighs everything below it, as long as size stays under a million. Never 0: these runs don't finish
inline size_t hof_score(const GameRecord & r, const void * code, uint32_t max_moves_per_game) {
    const size_t GAME = 1000000000000000ull, MOVE = 1000000;
    size_t most = games_in(r) * max_moves_per_game;
    return record_cost(r) * GAME + (most - std::min<size_t>(r.moves, most)) * MOVE + State::engine->size(code);
}

// The survivors' records against the old hall, brought up to date: their games against `removed` swapped for their games
// against `added`. `pair(me, them)` plays a genome's two games against one opponent (see board_pair()). Each survivor's
// score is then set by the test from its new record
template <class Pair>
void swap_famer(const void * added, const void * removed, Program * survivors, size_t n, Pair pair) {
    for (size_t i = 0; i < n; i++) {
        State::engine->load(survivors[i].code);
        State::comp->load(removed);
        survivors[i].games -= pair(State::engine, State::comp);
        State::comp->load(added);
        survivors[i].games += pair(State::engine, State::comp);
    }
}

// What a board game's turn came to, from the side of whoever just moved. Forfeit is an illegal move (or the runtime cap),
// which doesn't count as a legal move; Loss is a legal move that still lost (Go's final count, say)
enum class Turn { Ongoing, Win, Tie, Loss, Forfeit };

// Plays `first` (who moves first) against `second` in game G, one engine run per move. With `show`, every position goes
// into it, noted with what happened.
// G provides: STYLE/FIRST/SECOND names, WIDTH/HEIGHT, OUTPUT_BYTES (how many output bytes a move reads), MAX_MOVES (the
// most moves one side can make in a game), DRAWS_LOSE (a draw is a loss for both sides), view(input) (the board as the mover sees it), play(output, what) (makes the
// mover's move, describing it in `what`) and frame() (the board for a Showcase)
template <class G>
GameResult board_game(Engine * first, Engine * second, Showcase * show = nullptr, const std::string & first_name = "", const std::string & second_name = "") {
    G game;
    GameResult result;
    if (show) {
        show->frames.push_back(game.frame());
        show->notes.push_back(first_name + " is " + G::FIRST + ", " + second_name + " is " + G::SECOND);
    }
    for (bool first_moves = true;; first_moves = !first_moves) {
        alignas(256) char input[256] = {0};
        alignas(256) char output[256] = {0};
        game.view(input);
        std::string what;
        Turn turn;
        if ((first_moves ? first : second)->run(input, output, State::max_runtime) == State::max_runtime)
            turn = Turn::Forfeit, what = "hit the runtime cap and forfeits";
        else
            turn = game.play(output, what);
        if (turn != Turn::Forfeit)
            (first_moves ? result.first_moves : result.second_moves)++;
        if (show) {
            const std::string & name = first_moves ? first_name : second_name, & other = first_moves ? second_name : first_name;
            std::string note = name + " (" + (first_moves ? G::FIRST : G::SECOND) + ") " + what;
            if (turn == Turn::Win)
                note += ". " + name + " wins";
            else if (turn == Turn::Loss)
                note += ". " + other + " wins";
            else if (turn == Turn::Forfeit)
                note += ". " + other + " wins on the forfeit";
            else if (turn == Turn::Tie)
                note += G::DRAWS_LOSE ? ". Draw, a loss for both" : ". Draw";
            show->frames.push_back(game.frame());
            show->notes.push_back(note);
        }
        if (turn != Turn::Ongoing) {
            Outcome mover = turn == Turn::Win ? Outcome::Win : turn == Turn::Tie ? Outcome::Tie : turn == Turn::Loss ? Outcome::Loss : Outcome::Forfeit;
            if (turn == Turn::Tie && G::DRAWS_LOSE)
                result.first = result.second = Outcome::Loss;
            else
                result.set(first_moves, mover);
            return result;
        }
    }
}

// A genome's two games against one opponent, moving first and then second. Learning engines get each game's cost over
// 3: 0 for a win, 1/3 for a tie, 2/3 for a loss, 1 for a forfeit
template <class G>
GameRecord board_pair(Engine * me, Engine * them) {
    GameRecord r;
    GameResult a = board_game<G>(me, them);
    me->reward(game_cost(a.first) / 3.0f);
    add_game(r, a.first, a.first_moves);
    GameResult b = board_game<G>(them, me);
    me->reward(game_cost(b.second) / 3.0f);
    add_game(r, b.second, b.second_moves);
    return r;
}

// The genome against every hall of famer
template <class G>
GameRecord board_hof_record(const void * code) {
    State::engine->load(code);
    GameRecord r;
    for (size_t i = 0; i < State::total_famers; i++) {
        State::comp->load(State::hall_of_fame[i]);
        r += board_pair<G>(State::engine, State::comp);
    }
    return r;
}

// board_hof_record() for engines that batch (NetworkGPU): every child's games against the hall of fame advance a move
// per batch. A network answers the same input the same way, so within a move each (genome, input) runs once: a hall of
// famer's first move, say, is run once rather than once per child. reward() is skipped, since batching engines don't learn
template <class G>
std::vector<GameRecord> board_hof_batch(const Program * children, size_t n) {
    struct Game { G game; uint32_t child, famer, child_moves; bool child_first, first_moves; };
    std::vector<Game> games;
    games.reserve(n * State::total_famers * 2);
    for (size_t c = 0; c < n; c++)
        for (size_t f = 0; f < State::total_famers; f++)
            for (bool child_first : {true, false})
                games.push_back({G(), (uint32_t)c, (uint32_t)f, 0, child_first, true});
    std::vector<GameRecord> records(n);
    std::vector<size_t> active(games.size());
    for (size_t i = 0; i < active.size(); i++)
        active[i] = i;

    State::engine->batch_begin();
    std::unordered_map<std::string, size_t> asked;   // genome + input -> its slot in this move's batch
    std::vector<size_t> slot(games.size());
    std::vector<char> in, out;
    std::vector<BatchRun> runs;
    while (!active.empty()) {
        asked.clear();
        in.clear();
        for (size_t i : active) {
            Game & g = games[i];
            const void * code = g.child_first == g.first_moves ? children[g.child].code : State::hall_of_fame[g.famer];
            alignas(256) char input[256] = {0};
            g.game.view(input);
            std::string key(reinterpret_cast<const char *>(&code), sizeof code);
            key.append(input, 256);
            auto [at, fresh] = asked.try_emplace(std::move(key), asked.size());
            if (fresh) {
                in.insert(in.end(), input, input + 256);
                runs.push_back({code, nullptr, nullptr, State::max_runtime, 0});
            }
            slot[i] = at->second;
        }
        out.assign(in.size(), 0);
        for (size_t r = 0; r < runs.size(); r++) {
            runs[r].input = &in[r * 256];
            runs[r].output = &out[r * 256];
        }
        for (size_t first = 0; first < runs.size(); first += 65536)
            State::engine->run_batch(runs.data() + first, std::min<size_t>(65536, runs.size() - first));

        size_t still = 0;
        for (size_t i : active) {
            Game & g = games[i];
            const BatchRun & r = runs[slot[i]];
            std::string what;
            Turn turn = r.fires == State::max_runtime ? Turn::Forfeit : g.game.play(&out[slot[i] * 256], what);
            bool child_moved = g.child_first == g.first_moves;
            if (child_moved && turn != Turn::Forfeit)
                g.child_moves++;
            if (turn == Turn::Ongoing) {
                g.first_moves = !g.first_moves;
                active[still++] = i;
                continue;
            }
            Outcome mover = turn == Turn::Win ? Outcome::Win : turn == Turn::Tie ? Outcome::Tie : turn == Turn::Loss ? Outcome::Loss : Outcome::Forfeit;
            Outcome child = turn == Turn::Tie && G::DRAWS_LOSE ? Outcome::Loss : child_moved ? mover : other_side(mover);
            add_game(records[g.child], child, g.child_moves);
        }
        active.resize(still);
        runs.clear();
    }
    return records;
}

// Tic_Off's equivalent for any board game G: every genome plays the whole hall of fame
template <class G>
class Board_Off : public Test {
    public:
        int output_bytes() const override { return G::OUTPUT_BYTES; }
        bool plays_hall() const override { return true; }

        void score_into(Program & child) const override {
            child.games = board_hof_record<G>(child.code);
            child.score = hof_score(child.games, child.code, G::MAX_MOVES);
        }

        void score_batch(Program * children, size_t n) const override {
            if (!State::engine->batches())
                return Test::score_batch(children, n);
            std::vector<GameRecord> records = board_hof_batch<G>(children, n);
            for (size_t c = 0; c < n; c++) {
                children[c].games = records[c];
                children[c].score = hof_score(records[c], children[c].code, G::MAX_MOVES);
            }
        }

        size_t score(const void * code) const override {
            return hof_score(board_hof_record<G>(code), code, G::MAX_MOVES);
        }

        void hall_changed(const void * added, const void * removed, Program * survivors, size_t n) const override {
            swap_famer(added, removed, survivors, n, board_pair<G>);
            for (size_t i = 0; i < n; i++)
                survivors[i].score = hof_score(survivors[i].games, survivors[i].code, G::MAX_MOVES);
        }

        std::string display(const void * code) const override {
            return record_str(board_hof_record<G>(code));
        }

        // Every move of a game against itself
        uint64_t fingerprint(const void * code) const override {
            Hashing h(State::engine, G::OUTPUT_BYTES);
            h.load(code);
            board_game<G>(&h, &h);
            return h.hash;
        }

        Showcase showcase(const void * first, const void * second) const override {
            Showcase show;
            show.title = std::string("Champion vs runner-up, one game each as ") + G::FIRST;
            show.style = G::STYLE;
            show.width = G::WIDTH;
            show.height = G::HEIGHT;
            State::engine->load(first);
            State::comp->load(second);
            board_game<G>(State::engine, State::comp, &show, "Champion", "Runner-up");
            State::engine->load(first);
            State::comp->load(second);
            board_game<G>(State::comp, State::engine, &show, "Runner-up", "Champion");
            return show;
        }
};
