#pragma once
#include <state.hpp>
#include <cstring>
#include <string>
#include <vector>
#include <unordered_map>

inline bool won(char board[256], char player) {
    return
        (board[0] == player && board[1] == player && board[2] == player) ||
        (board[3] == player && board[4] == player && board[5] == player) ||
        (board[6] == player && board[7] == player && board[8] == player) ||
        (board[0] == player && board[3] == player && board[6] == player) ||
        (board[1] == player && board[4] == player && board[7] == player) ||
        (board[2] == player && board[5] == player && board[8] == player) ||
        (board[0] == player && board[4] == player && board[8] == player) ||
        (board[2] == player && board[4] == player && board[6] == player);
}

inline bool place(char board[256], unsigned char spot, char player) {
    if (spot >= 9)
        return true;
    if (board[spot] == ' ') {
        board[spot] = player;
        return false;
    }
    return true;
}

inline void flip(char board[256]) {
    for (int i = 0; i < 9; i++) {
        switch (board[i]) {
            case 'X': board[i] = 'O'; break;
            case 'O': board[i] = 'X'; break;
        }
    }
}

// Every engine call goes through here so a genome only ever has to learn
// to play as X -- flips the board into X-perspective for an 'O' move and
// flips it back right after, regardless of which test is calling.
inline size_t run_as_x(Engine * engine, char board[256], char output[256], size_t max, char mark) {
    bool mirrored = (mark == 'O');
    if (mirrored) flip(board);
    size_t cost = engine->run(board, output, max);
    if (mirrored) flip(board);
    return cost;
}

inline int fight(Engine * first, Engine * second) {
    alignas(256) char board[256] = "         ";
    alignas(256) char output[256] = {0};
    for (int turn = 0; turn < 9; turn++) {
        Engine * mover = (turn % 2 == 0) ? first : second;
        char mark = (turn % 2 == 0) ? 'X' : 'O';
        if (run_as_x(mover, board, output, State::max_runtime, mark) == State::max_runtime || place(board, output[0], mark))
            return (turn % 2 == 0) ? -1 : 1;
        if (won(board, mark))
            return (turn % 2 == 0) ? 1 : -1;
    }
    return 0;
}

// Self-pairing plays out normally (decisive nets 1, same as any mixed
// record) -- only a true tie needs a special case, since neither direction
// alone can ever score a tie's full 2.
inline int hof_wins(const void * code) {
    State::engine->load(code);
    int wins = 0;
    for (size_t i = 0; i < State::total_famers; i++) {
        State::comp->load(State::hall_of_fame[i]);
        // Reward cost per game from the genome's side: win 0, tie 0.5, loss 1. The frozen hall of famer ignores it
        int a = fight(State::engine, State::comp);
        State::engine->reward((1 - a) / 2.0f);
        int b = fight(State::comp, State::engine);
        State::engine->reward((1 + b) / 2.0f);
        if (a == 0 && b == 0 && State::engine->equal(code, State::hall_of_fame[i])) {
            wins += 2;
        } else {
            if (a == 1) wins++;
            if (b == -1) wins++;
        }
    }
    return wins;
}

inline int hof_cost(const void * code) {
    return (int)(State::total_famers * 2) - hof_wins(code);
}

// Exhaustive minimax-style search: `player` is the mark under test, run
// through the engine every time; `other`'s moves are tried out directly,
// covering every possible reply rather than just one opponent's play.
// Search holds what one search adds up, kept per search so many can be in flight on one thread (BaldwinianGPU's fibers)
struct Search {
    size_t runtime = 0;
    size_t wins = 0;
};

inline size_t exhaustive_play(Search & search, char board[256], char output[256], int empty, char player, char other) {
    alignas(256) char save_board[256];
    size_t total_recursive_score = 0;
    size_t games_left[] = {1, 1, 1, 2, 3, 8, 15, 48, 105};

    for (int i = 0; i < 9 && search.runtime <= State::max_runtime; i++) {
        if (board[i] != ' ')
            continue;
        memcpy(save_board, board, 256);
        save_board[i] = other;
        // Each line's end rewards the moves since the last line ended: win 0, tie 0.5, loss 1
        if (won(save_board, other)) {
            State::engine->reward(1);
            total_recursive_score += games_left[empty - 1];
            continue;
        }

        search.runtime += run_as_x(State::engine, save_board, output, State::max_runtime - search.runtime, player);
        if (place(save_board, output[0], player)) {
            State::engine->reward(1);
            total_recursive_score += games_left[empty - 1];
            continue;
        }

        if (won(save_board, player)) {
            State::engine->reward(0);
            search.wins += games_left[empty - 1];
        }
        else if (empty)
            total_recursive_score += exhaustive_play(search, save_board, output, empty - 2, player, other);
        else
            State::engine->reward(0.5f);
    }
    return total_recursive_score;
}

inline void first_turn_x(Search & search, char board[256], char output[256]) {
    search.runtime = run_as_x(State::engine, board, output, State::max_runtime, 'X');
}

// Batched play for engines that batch (NetworkGPU): every genome's runs go to the engine together, a game turn or search
// level at a time. A network answers a board the same way every time, so each (genome, board) runs once per BatchPlay.
// reward() is skipped, since batching engines don't learn
class BatchPlay {
    public:
        struct Answer { char move; size_t fires; };

    private:
        struct Ask { uint64_t key; const void * code; char seen[9]; };
        std::unordered_map<const void *, uint64_t> ids;
        std::unordered_map<uint64_t, Answer> memo;
        std::vector<Ask> asks;

        // The board as the mover sees it (always playing X), keyed with its genome
        uint64_t key(const void * code, const char board[9], char mark, char seen[9]) {
            uint64_t k = ids.try_emplace(code, ids.size()).first->second;
            for (int i = 0; i < 9; i++) {
                seen[i] = mark == 'O' && board[i] != ' ' ? (board[i] == 'X' ? 'O' : 'X') : board[i];
                k = k * 3 + (seen[i] == 'X' ? 1 : seen[i] == 'O' ? 2 : 0);
            }
            return k;
        }

    public:
        BatchPlay() { State::engine->batch_begin(); }

        void want(const void * code, const char board[9], char mark) {
            Ask a;
            a.key = key(code, board, mark, a.seen);
            a.code = code;
            if (memo.try_emplace(a.key, Answer{0, 0}).second)
                asks.push_back(a);
        }

        // Runs everything wanted since the last flush
        void flush() {
            for (size_t first = 0; first < asks.size(); first += 65536) {
                size_t k = std::min<size_t>(65536, asks.size() - first);
                std::vector<char> in(k * 256, 0), out(k * 256, 0);
                std::vector<BatchRun> runs(k);
                for (size_t i = 0; i < k; i++) {
                    memcpy(&in[i * 256], asks[first + i].seen, 9);
                    runs[i] = {asks[first + i].code, &in[i * 256], &out[i * 256], State::max_runtime, 0};
                }
                State::engine->run_batch(runs.data(), k);
                for (size_t i = 0; i < k; i++)
                    memo[asks[first + i].key] = {out[i * 256], runs[i].fires};
            }
            asks.clear();
        }

        const Answer & get(const void * code, const char board[9], char mark) {
            char seen[9];
            return memo.at(key(code, board, mark, seen));
        }
};

// hof_wins() for many genomes at once, every game advancing a turn per batch
inline std::vector<int> hof_wins_batch(const Program * children, size_t n, BatchPlay & play) {
    struct Game { uint32_t child, famer; bool child_first; char board[9]; int result; bool done; };
    std::vector<Game> games;
    for (size_t c = 0; c < n; c++)
        for (size_t f = 0; f < State::total_famers; f++)
            for (bool child_first : {true, false})
                games.push_back({(uint32_t)c, (uint32_t)f, child_first, {' ', ' ', ' ', ' ', ' ', ' ', ' ', ' ', ' '}, 0, false});
    for (int turn = 0; turn < 9; turn++) {
        char mark = turn % 2 == 0 ? 'X' : 'O';
        auto mover = [&](const Game & g) { return (turn % 2 == 0) == g.child_first ? children[g.child].code : State::hall_of_fame[g.famer]; };
        for (const Game & g : games)
            if (!g.done)
                play.want(mover(g), g.board, mark);
        play.flush();
        for (Game & g : games) {
            if (g.done)
                continue;
            const BatchPlay::Answer & a = play.get(mover(g), g.board, mark);
            if (a.fires == State::max_runtime || place(g.board, a.move, mark)) {
                g.result = turn % 2 == 0 ? -1 : 1;
                g.done = true;
            }
            else if (won(g.board, mark)) {
                g.result = turn % 2 == 0 ? 1 : -1;
                g.done = true;
            }
        }
    }
    std::vector<int> wins(n, 0);
    for (size_t g = 0; g < games.size(); g += 2) {
        int a = games[g].result, b = games[g + 1].result;
        size_t c = games[g].child;
        if (a == 0 && b == 0 && State::engine->equal(children[c].code, State::hall_of_fame[games[g].famer]))
            wins[c] += 2;
        else {
            if (a == 1) wins[c]++;
            if (b == -1) wins[c]++;
        }
    }
    return wins;
}

// first_turn_x() + exhaustive_play() for both sides, many genomes at once, a search level per batch
inline void exhaustive_batch(const Program * children, size_t n, BatchPlay & play, std::vector<size_t> & lost, std::vector<size_t> & runtime) {
    struct Node { uint32_t child; char board[9]; int empty; char player, other; bool opening; };
    static const size_t games_left[] = {1, 1, 1, 2, 3, 8, 15, 48, 105};
    lost.assign(n, 0);
    runtime.assign(n, 0);
    std::vector<Node> level, asks;
    for (size_t c = 0; c < n; c++) {
        asks.push_back({(uint32_t)c, {' ', ' ', ' ', ' ', ' ', ' ', ' ', ' ', ' '}, 8, 'X', 'O', true});
        level.push_back({(uint32_t)c, {' ', ' ', ' ', ' ', ' ', ' ', ' ', ' ', ' '}, 9, 'O', 'X', false});
    }
    while (!level.empty() || !asks.empty()) {
        for (const Node & node : level)
            for (int i = 0; i < 9; i++) {
                if (node.board[i] != ' ')
                    continue;
                Node next = node;
                next.board[i] = node.other;
                if (won(next.board, node.other))
                    lost[node.child] += games_left[node.empty - 1];
                else
                    asks.push_back(next);
            }
        level.clear();
        for (const Node & a : asks)
            play.want(children[a.child].code, a.board, a.player);
        play.flush();
        for (Node & a : asks) {
            const BatchPlay::Answer & r = play.get(children[a.child].code, a.board, a.player);
            runtime[a.child] += r.fires;
            if (place(a.board, r.move, a.player))
                lost[a.child] += a.opening ? 384 : games_left[a.empty - 1];
            else if (a.opening)
                level.push_back({a.child, {}, 8, 'X', 'O', false}), memcpy(level.back().board, a.board, 9);
            else if (!won(a.board, a.player) && a.empty)
                level.push_back({a.child, {}, a.empty - 2, a.player, a.other, false}), memcpy(level.back().board, a.board, 9);
        }
        asks.clear();
    }
}
