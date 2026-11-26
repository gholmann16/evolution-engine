#include <stdio.h>
#include <unistd.h>
#include <signal.h>
#include <stdlib.h>
#include <time.h>
#include <iostream>
#include <state.hpp>
#include <fstream>
#include <functional>
#include <cstring>
#include <algorithm>

void * last_code = NULL;

// Test::fingerprint() of a copy, so a learning engine (Lamarckian) can't write back into the real genome
static uint64_t fingerprint_of(const void * code) {
    std::string copy = *static_cast<const std::string *>(code);
    return State::test->fingerprint(&copy);
}

void populate(const void * ancestor) {
    auto make = [&]() -> void * {
        return ancestor ? new std::string(*static_cast<const std::string *>(ancestor)) : State::engine->ancestor_prog();
    };
    for (size_t famer = 0; famer < State::total_famers; famer++)
        State::hall_of_fame[famer] = make();
    // Every slot starts as the same ancestor, so one fingerprint covers them all
    State::Famer start;
    if (State::total_famers) {
        start.size = State::engine->size(State::hall_of_fame[0]);
        start.fingerprint = State::behavior_hall ? fingerprint_of(State::hall_of_fame[0]) : 0;
    }
    State::hall_info.assign(State::total_famers, start);
    for (size_t child = 0; child < State::total_creatures; child++)
        State::children[child].code = make();
}

// Returns false = end program
bool cli_interpret() {
    // A repeat is a champion the hall already has: same answers to the test's fixed inputs under behavior_hall,
    // similar wiring (Engine::equal()) otherwise or when the test has no fingerprint
    uint64_t print = State::behavior_hall ? fingerprint_of(State::children[0].code) : 0;
    bool repeat = false;
    for (size_t i = 0; i < State::total_famers; i++) {
        if (print ? State::hall_info[i].fingerprint == print : State::engine->equal(State::children[0].code, State::hall_of_fame[i])) {
            repeat = true;
            break;
        }
    }
    bool hall = State::test->plays_hall();
    if (repeat)
        // Hall-of-fame runs never give up, so repetitions only keeps driving mutation; it stops where clamped_sub() floors
        State::repetitions = hall ? std::min(State::repetitions + 1, State::def_rand) : State::repetitions + 1;
    else if (State::total_famers) {
        int last = State::total_famers - 1;
        void * save = State::hall_of_fame[last];
        // What it won with, before hall_changed() re-scores it against a hall that includes itself
        State::Famer joined;
        joined.generation = State::runs;
        joined.ancestor = false;
        joined.score = State::children[0].score;
        joined.size = State::engine->size(State::children[0].code);
        joined.games = State::children[0].games;
        joined.fingerprint = print;
        State::repetitions = 0;   // before survivors(): Above_Average keeps more of them the fewer repetitions there are
        // The survivors' scores were against the old hall: swap the oldest famer's games for the new champion's.
        // Before copy_into(), which overwrites the famer being dropped
        size_t keep = hall ? std::min(State::evolver->survivors(), State::total_creatures) : 0;
        if (hall && !State::engine->learns())
            State::test->hall_changed(State::children[0].code, save, State::children, keep);
        std::memmove(State::hall_of_fame + 1, State::hall_of_fame, last * sizeof(void *));
        State::hall_of_fame[0] = save;
        State::engine->copy_into(State::children[0].code, State::hall_of_fame[0]);
        State::hall_info.pop_back();
        State::hall_info.insert(State::hall_info.begin(), joined);
        // A learning genome's games depend on every game before them, so they can't be swapped one famer at a time
        if (hall && State::engine->learns())
            parallel_score(0, keep);
        if (hall)
            std::stable_sort(State::children, State::children + keep, Evolver::compare_ratings);
    }

    static double last = 0;
    static double average = 0;
    double time_taken = (clock() - last) / CLOCKS_PER_SEC;
    last = clock();
    average = (average * (State::runs - 1) + time_taken) / State::runs;
    const GameRecord & games = State::children[0].games;
    std::string record = games.won + games.tied + games.lost + games.forfeited ?
        " (" + std::to_string(games.won) + " won, " + std::to_string(games.tied) + " tied, " + std::to_string(games.lost) + " lost, " +
        std::to_string(games.forfeited) + " forfeited)" : "";
    printf("Winner of generation %zu won with a score of %zu%s, size %zu, (%zu previously wins) (seed is %zu). Time used %lf (average is %lf).\n",
        State::runs, State::children[0].score, record.c_str(), State::engine->size(State::children[0].code), State::repetitions, State::seed, time_taken, average
    );

    // A hall-of-fame test has no finished state: whatever's best only has to beat the champions so far
    if (hall)
        return true;
    if (State::children[0].score == 0) {
        puts("Solved");
        return false;
    }
    // Was "State::def_rand - State::repetitions == 50" -- an exact-equality
    // check on an unsigned subtraction that skips right over the trigger
    // value (never firing at all) whenever def_rand < 50, letting
    // repetitions keep climbing until it hits def_rand exactly and the
    // randomness passed to evolve() bottoms out at a live SIGFPE (see
    // clamped_sub in state.hpp). >= is robust regardless of def_rand.
    else if (State::repetitions >= State::def_rand) {
        puts("I give up");
        return false;
    }
    else
        return true;
}

static volatile bool running = true;

void quit(int sig) {
    running = false;
}

void time_func(void(Evolver::*fn)() const, const char * line) {
    double before = clock();
    (State::evolver->*fn)();
    double after = clock();
    if (State::verbose) {
        printf("Time %s: %lf\n", line, (after - before) / CLOCKS_PER_SEC);
    }
}

int runner() {
    signal(SIGINT, quit);

    int percentile[] = {100, 99, 98, 97, 96, 95, 94, 93, 92, 91, 90, 80, 70, 60, 50, 40, 30, 20, 10, 9, 8, 7, 6, 5, 4, 3, 2, 1, 0};
    for (int& mod : percentile) {
        mod *= (State::total_creatures - 1);
        mod /= 100;
    }

    // Clear past data
    std::ofstream ofs(State::output, std::ofstream::out | std::ofstream::trunc);
    ofs.close();

    while (running && State::runs < State::max_executions) {
        // Determinism
        srand(State::seed + State::runs);

        time_func(&Evolver::evolve, "generating");
        time_func(&Evolver::score_all, "scoring");
        time_func(&Evolver::sort, "sorting");

        std::ofstream file(State::output, std::ios::app);

        State::runs++;
        file << State::runs;
        for (int x : percentile) {
            // state.children[x].score = absolute->score(state.children[x].code, engine, &state);
            file << " " << State::children[x].score;
        }
        file << "\n";
        file.close();

        std::ofstream graph_out("graph.txt");
        graph_out << State::engine->debug(State::children[0].code) << std::endl;

        if (cli_interpret() == false)
            break;
    }

    return 0;
}
