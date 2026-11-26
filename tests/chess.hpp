#pragma once
#include "hall_of_fame.hpp"
#include <cstdint>
#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <vector>

// Chess for Board_Off. Input is the board, always from the mover's side (its pieces uppercase, its back rank first):
//   [0..63]   square = rank * 8 + file: KQRBNP its own pieces, kqrbnp the opponent's, ' ' empty
// Output[0] is the square to move from and output[1] the square to move to, on that same board. Anything that isn't a
// legal move forfeits, like an illegal tic-tac-toe move, so a genome has to learn the rules before it can play.
// Promotions are always to a queen. Draws follow the real rules: stalemate, threefold repetition, the 50-move rule, and
// too little material for either side to ever mate. MAX_PLIES is only a safety net, also a draw; the 50-move rule and
// repetition end shuffling games long before it
struct Chess {
    static constexpr const char * STYLE = "chess";
    static constexpr const char * FIRST = "White";
    static constexpr const char * SECOND = "Black";
    static constexpr int WIDTH = 8, HEIGHT = 8, MAX_PLIES = 500, MAX_MOVES = MAX_PLIES / 2, OUTPUT_BYTES = 2;
    // Every draw is a loss for both sides, so playing for a draw never pays: a genome has to keep playing legal moves
    // until the opponent forfeits or is mated
    static constexpr bool DRAWS_LOSE = true;

    struct Move { int8_t from, to; };

    static bool is_white(char c) { return c >= 'A' && c <= 'Z'; }
    static bool is_black(char c) { return c >= 'a' && c <= 'z'; }
    static char kind(char c) { return c | 32; }   // lowercase, ' ' stays ' '

    struct Position {
        char b[64];          // square = rank * 8 + file, rank 0 is White's back rank. KQRBNP White, kqrbnp Black
        bool white = true;   // side to move
        bool castle[4] = {true, true, true, true};   // White king side, White queen side, Black king side, Black queen side
        int ep = -1;         // the square a pawn just skipped, capturable en passant

        Position() {
            memcpy(b, "RNBQKBNRPPPPPPPP                                pppppppprnbqkbnr", 64);
        }

        static bool own(char c, bool w) { return w ? is_white(c) : is_black(c); }

        bool attacked(int sq, bool by_white) const {
            static const int knight[8][2] = {{1, 2}, {2, 1}, {2, -1}, {1, -2}, {-1, -2}, {-2, -1}, {-2, 1}, {-1, 2}};
            static const int around[8][2] = {{1, 0}, {1, 1}, {0, 1}, {-1, 1}, {-1, 0}, {-1, -1}, {0, -1}, {1, -1}};
            int r = sq / 8, f = sq % 8;
            auto at = [&](int rr, int ff, char piece) {
                return rr >= 0 && rr < 8 && ff >= 0 && ff < 8 && b[rr * 8 + ff] == (by_white ? piece - 32 : piece);
            };
            int pawn_rank = by_white ? r - 1 : r + 1;
            if (at(pawn_rank, f - 1, 'p') || at(pawn_rank, f + 1, 'p'))
                return true;
            for (auto & d : knight)
                if (at(r + d[0], f + d[1], 'n'))
                    return true;
            for (auto & d : around)
                if (at(r + d[0], f + d[1], 'k'))
                    return true;
            for (auto & d : around) {
                char slider = d[0] && d[1] ? 'b' : 'r';
                for (int rr = r + d[0], ff = f + d[1]; rr >= 0 && rr < 8 && ff >= 0 && ff < 8; rr += d[0], ff += d[1]) {
                    char c = b[rr * 8 + ff];
                    if (c == ' ')
                        continue;
                    if (own(c, by_white) && (kind(c) == 'q' || kind(c) == slider))
                        return true;
                    break;
                }
            }
            return false;
        }

        int king(bool w) const {
            for (int sq = 0; sq < 64; sq++)
                if (b[sq] == (w ? 'K' : 'k'))
                    return sq;
            return -1;
        }

        bool in_check() const {
            int k = king(white);
            return k >= 0 && attacked(k, !white);
        }

        // Moves that follow how pieces move, before checking whether they leave the mover's own king in check
        void pseudo(std::vector<Move> & list) const {
            static const int knight[8][2] = {{1, 2}, {2, 1}, {2, -1}, {1, -2}, {-1, -2}, {-2, -1}, {-2, 1}, {-1, 2}};
            static const int around[8][2] = {{1, 0}, {1, 1}, {0, 1}, {-1, 1}, {-1, 0}, {-1, -1}, {0, -1}, {1, -1}};
            auto add = [&](int from, int to) { list.push_back({(int8_t)from, (int8_t)to}); };
            auto open = [&](int rr, int ff) { return rr >= 0 && rr < 8 && ff >= 0 && ff < 8 && !own(b[rr * 8 + ff], white); };
            for (int sq = 0; sq < 64; sq++) {
                char c = b[sq];
                if (!own(c, white))
                    continue;
                int r = sq / 8, f = sq % 8;
                switch (kind(c)) {
                    case 'p': {
                        int dir = white ? 1 : -1, ahead = r + dir;
                        if (ahead < 0 || ahead > 7)
                            break;
                        if (b[ahead * 8 + f] == ' ') {
                            add(sq, ahead * 8 + f);
                            if (r == (white ? 1 : 6) && b[(r + 2 * dir) * 8 + f] == ' ')
                                add(sq, (r + 2 * dir) * 8 + f);
                        }
                        for (int df : {-1, 1}) {
                            int ff = f + df, to = ahead * 8 + ff;
                            if (ff >= 0 && ff < 8 && (own(b[to], !white) || to == ep))
                                add(sq, to);
                        }
                        break;
                    }
                    case 'n':
                        for (auto & d : knight)
                            if (open(r + d[0], f + d[1]))
                                add(sq, (r + d[0]) * 8 + f + d[1]);
                        break;
                    case 'k': {
                        for (auto & d : around)
                            if (open(r + d[0], f + d[1]))
                                add(sq, (r + d[0]) * 8 + f + d[1]);
                        int home = white ? 4 : 60;
                        bool them = !white;
                        char rook = white ? 'R' : 'r';
                        if (sq == home && castle[white ? 0 : 2] && b[home + 1] == ' ' && b[home + 2] == ' ' && b[home + 3] == rook &&
                            !attacked(home, them) && !attacked(home + 1, them) && !attacked(home + 2, them))
                            add(sq, home + 2);
                        if (sq == home && castle[white ? 1 : 3] && b[home - 1] == ' ' && b[home - 2] == ' ' && b[home - 3] == ' ' && b[home - 4] == rook &&
                            !attacked(home, them) && !attacked(home - 1, them) && !attacked(home - 2, them))
                            add(sq, home - 2);
                        break;
                    }
                    default:   // bishop, rook, queen
                        for (auto & d : around) {
                            bool diagonal = d[0] && d[1];
                            if (kind(c) == 'b' && !diagonal)
                                continue;
                            if (kind(c) == 'r' && diagonal)
                                continue;
                            for (int rr = r + d[0], ff = f + d[1]; open(rr, ff); rr += d[0], ff += d[1]) {
                                add(sq, rr * 8 + ff);
                                if (b[rr * 8 + ff] != ' ')
                                    break;
                            }
                        }
                }
            }
        }

        void apply(Move m) {
            char c = b[m.from];
            int from_rank = m.from / 8, to_rank = m.to / 8;
            if (kind(c) == 'p' && m.to == ep && m.from % 8 != m.to % 8)
                b[m.to + (white ? -8 : 8)] = ' ';
            if (kind(c) == 'k' && abs(m.to - m.from) == 2) {
                int rook_from = m.to > m.from ? m.from + 3 : m.from - 4, rook_to = (m.from + m.to) / 2;
                b[rook_to] = b[rook_from];
                b[rook_from] = ' ';
            }
            ep = kind(c) == 'p' && abs(to_rank - from_rank) == 2 ? (m.from + m.to) / 2 : -1;
            b[m.to] = c;
            b[m.from] = ' ';
            if (kind(c) == 'p' && (to_rank == 0 || to_rank == 7))
                b[m.to] = white ? 'Q' : 'q';
            for (int s : {(int)m.from, (int)m.to}) {
                if (s == 4) castle[0] = castle[1] = false;
                if (s == 60) castle[2] = castle[3] = false;
                if (s == 7) castle[0] = false;
                if (s == 0) castle[1] = false;
                if (s == 63) castle[2] = false;
                if (s == 56) castle[3] = false;
            }
            white = !white;
        }

        std::vector<Move> legal_moves() const {
            std::vector<Move> list, legal;
            pseudo(list);
            for (Move m : list) {
                Position next = *this;
                next.apply(m);
                int k = next.king(white);
                if (k < 0 || !next.attacked(k, next.white))
                    legal.push_back(m);
            }
            return legal;
        }

        // Neither side can ever mate: kings only, a lone knight or bishop, or only bishops that all stand on one color
        bool insufficient() const {
            int minors = 0, knights = 0, bishop_colors = 0;
            for (int sq = 0; sq < 64; sq++)
                switch (kind(b[sq])) {
                    case 'p': case 'r': case 'q': return false;
                    case 'n': minors++, knights++; break;
                    case 'b': minors++, bishop_colors |= 1 << ((sq / 8 + sq % 8) % 2); break;
                }
            return minors <= 1 || (knights == 0 && bishop_colors != 3);
        }

        // What makes two positions the same for repetition: pieces, side to move, castling rights, en passant square
        std::string key() const {
            std::string k(b, 64);
            k += (char)(white | castle[0] << 1 | castle[1] << 2 | castle[2] << 3 | castle[3] << 4);
            k += (char)ep;
            return k;
        }
    };

    Position pos;
    int ply = 0;
    int quiet = 0;   // plies since the last capture or pawn move, for the 50-move rule
    std::vector<Move> legal = pos.legal_moves();
    std::vector<std::string> since_quiet = {pos.key()};   // positions since then, the only ones that can repeat

    // A square as the mover sees it: Black's board is flipped so it also plays up the board
    int seen(int sq) const { return pos.white ? sq : sq ^ 56; }

    void view(char input[256]) const {
        for (int sq = 0; sq < 64; sq++) {
            char c = pos.b[seen(sq)];
            input[sq] = pos.white || c == ' ' ? c : c ^ 32;   // ^ 32 swaps case, so the mover's pieces are uppercase
        }
    }

    static std::string square(int sq) { return std::string(1, 'a' + sq % 8) + (char)('1' + sq / 8); }

    std::string describe(Move m) const {
        char c = pos.b[m.from];
        if (kind(c) == 'k' && abs(m.to - m.from) == 2)
            return m.to > m.from ? "O-O" : "O-O-O";
        bool capture = pos.b[m.to] != ' ' || (kind(c) == 'p' && m.to == pos.ep && m.from % 8 != m.to % 8);
        std::string text = square(m.from) + (capture ? "x" : "-") + square(m.to);
        if (kind(c) == 'p' && (m.to / 8 == 0 || m.to / 8 == 7))
            text += "=Q";
        return text;
    }

    Turn play(const char output[256], std::string & what) {
        unsigned from = (unsigned char)output[0], to = (unsigned char)output[1];
        if (from >= 64 || to >= 64) {
            what = "tried square " + std::to_string(from >= 64 ? from : to) + ", off the board, and forfeits";
            return Turn::Forfeit;
        }
        auto found = std::find_if(legal.begin(), legal.end(), [&](Move m) { return m.from == seen(from) && m.to == seen(to); });
        if (found == legal.end()) {
            what = "tried " + square(seen(from)) + "-" + square(seen(to)) + ", not a legal move, and forfeits";
            return Turn::Forfeit;
        }
        Move m = *found;
        bool irreversible = pos.b[m.to] != ' ' || kind(pos.b[m.from]) == 'p';
        what = "plays " + describe(m);
        pos.apply(m);
        ply++;
        legal = pos.legal_moves();
        bool check = pos.in_check();
        if (legal.empty()) {
            what += check ? "#, checkmate" : ", stalemate";
            return check ? Turn::Win : Turn::Tie;
        }
        if (check)
            what += "+";
        if (irreversible) {
            quiet = 0;
            since_quiet.clear();
        }
        else
            quiet++;
        since_quiet.push_back(pos.key());
        if (std::count(since_quiet.begin(), since_quiet.end(), since_quiet.back()) >= 3) {
            what += ", threefold repetition";
            return Turn::Tie;
        }
        if (quiet >= 100) {
            what += ", 50 moves without a capture or pawn move";
            return Turn::Tie;
        }
        if (pos.insufficient()) {
            what += ", too little material to mate";
            return Turn::Tie;
        }
        if (ply >= MAX_PLIES) {
            what += ", move limit";
            return Turn::Tie;
        }
        return Turn::Ongoing;
    }

    // Rank 8 first, the way a board is drawn
    std::string frame() const {
        std::string out;
        for (int r = 7; r >= 0; r--)
            out.append(pos.b + r * 8, 8);
        return out;
    }
};
