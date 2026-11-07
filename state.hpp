#pragma once
#include <stddef.h>
#include <memory>
#include <map>
#include <string>

class Test;

struct Program {
    void * code;
    size_t score;
};

// One run of a batch, with its own genome. Like run(): fires comes back capped at max, and output is left untouched when capped
struct BatchRun {
    const void * code;
    const char * input;
    char * output;
    size_t max;
    size_t fires;
};

class Engine {
public:
    virtual ~Engine() = default;
    bool trainable = false;

    // Stamped on by make_engine() at construction time, allows clone_engine() rebuild without reference
    int factory_id = -1;
    // virtual size_t train(void * code, char input[256], char output[256], size_t max) = 0;

    // Parse/JIT-compile a genome into whatever internal form `run()` needs.
    virtual void load(const void * code) = 0;
    /* 
        * input read only, output should be non freeable memory, too many allocs otherwise.
        * Return looptime/runtime, cost capped at `max`. What that cost actually counts differs per engine
        * (in future versions I'd like a sanity check like time or raw assembly ops)
        */
    virtual size_t run(char input[256], char output[256], size_t max) = 0;

    // Creates a default genome to start evolving from.
    virtual void * ancestor_prog() = 0;
    // Evolve `parent` into `child`. The lower the more aggressive
    virtual void evolve(const void * parent, void * child, size_t randomness) = 0;

    // Human-readable dump of a genome, should be an allocated string
    virtual std::string debug(const void * code) = 0;
    // Same as debug(), but with unreachable structure pruned
    virtual std::string clean_debug(const void * code) { return debug(code); }
    // Reads a genome back from debug()'s text, to start from a saved one. nullptr when the text isn't one of this engine's genomes
    virtual void * parse(const std::string & text) { return nullptr; }
    // Allocated string ready to be passed to assembler. Currently unused/unfinished in every engine
    virtual std::string compile(const void * code) = 0;
    // Possibily fuzzy equality check, used for hall-of-fame repeat detection and fitness pool diversity checks.
    virtual bool equal(const void * first, const void * second) = 0;
    // A size metric, used as a fitness tie-breaker.
    virtual size_t size(const void * code) = 0;
    // Wipe an allocated program and copy parent code into it.
    virtual void copy_into(const void * parent, void * child) = 0;
    // Cost (lower is better) of the run()s since the last call. Learning engines adjust weights from it, others ignore it
    virtual void reward(float cost) {}
    // Once per generation before evolve(), with the elites whose children evolve() makes
    virtual void guide(const Program * elites, size_t count) {}
    // Engines that run many genomes at once (NetworkGPU). Genomes passed to run_batch() stay unchanged until the next batch_begin()
    virtual bool batches() const { return false; }
    virtual void batch_begin() {}
    virtual void run_batch(BatchRun * runs, size_t n) {}
    // Engines that score many children at once by stepping every child's test together (BaldwinianGPU, LamarckianGPU).
    // False leaves the test to score them one by one
    virtual bool score_together(const Test * test, Program * children, size_t n) { return false; }
};


extern const char * engine_names[];
extern int num_engines;
// Builds a fresh instance of engine type `id` (an index into
// engine_names[], e.g. from the CLI/GUI's engine picker). engines.cpp is
// the one place that knows every concrete engine type, so construction
// lives there instead of a clone() override per class -- and nothing keeps
// a standing instance of each type around, so callers only ever pay for
// the ones they actually use.
Engine * make_engine(int id);
// Fresh instance of e's concrete type (no shared state with e). Needed so
// the scoring thread pool can hand each worker its own engine to
// load()/run() on -- load() mutates per-instance buffers (CSR arrays, JIT'd
// machine code, ...) that aren't safe to share across threads.
Engine * clone_engine(const Engine * e);

// Scores State::children[begin..total) using the same worker pool every
// generation's scoring already goes through (see evolvers/standard.hpp's
// ScorePool). Exposed here so the initial ancestor population -- built by
// cli.cpp/gui.cpp before any Evolver is involved -- doesn't have to score
// one genome at a time on a single thread: that was fine for the
// Brainfuck-family engines but, for the neural engine, one score() call is
// expensive enough that a 10,000-genome population could take minutes
// instead of seconds serially.
void parallel_score(size_t begin, size_t total);

// Saturating a-b, floored at 1 (never 0). A couple of call sites derive a
// "how aggressive should mutation be" value from State::def_rand minus
// however many generations have been stuck (evolvers/standard.hpp,
// evolvers/above_average.cpp) -- once the stuck count catches up to
// def_rand that difference hits exactly 0, and 0 is a live SIGFPE a few
// calls downstream (rand() % 0 / rng_below(0) in the engines, or a bare
// "/ (def_rand - 50)" in above_average.cpp). Plain size_t subtraction would
// also wrap to a huge number instead of erroring if b > a, which is just as
// wrong, so this floors instead of wrapping either way.
inline size_t clamped_sub(size_t a, size_t b) { return a > b ? a - b : 1; }

class Test {
public:
    virtual ~Test() = default;
    // lower is better
    virtual size_t score(const void * code) const = 0;
    // explains more in depth how a given genome did, e.g. how many times did it do a perfect job
    virtual std::string display(const void * code) const { return ""; }
    // How many leading output bytes score() reads, so engines can tell which outputs matter
    virtual int output_bytes() const { return 256; }
    // Scores n children at once. Tests override it to hand batching engines every child's runs together
    virtual void score_batch(Program * children, size_t n) const;
};

extern Test * tests[];
extern const char * test_names[];
extern int num_tests;

class Evolver {
public:
    virtual ~Evolver() = default;

    inline static bool compare_ratings(const Program& first, const Program &second) {
        return first.score < second.score;
    }

    // Decide how to allocate children slots and how many genomes survive
    virtual void evolve() const = 0;
    // Runs through and scores the genomes
    virtual void score_all() const = 0;
    // Decides which genomes "win" in a given generation, processing both randomness and diversity
    virtual void sort() const = 0;
};

extern Evolver * evolvers[];
extern const char * evolver_names[];
extern int num_evolvers;

namespace State {
    inline struct Program * children;
    inline size_t total_creatures = 10000;

    inline void ** hall_of_fame;
    inline size_t total_famers = 100;

    inline Test * test = nullptr;
    // thread_local: the scoring thread pool (see evolvers/standard.hpp) gives
    // each worker its own clone_engine() result and points that worker's
    // engine/comp at it, without touching the value the main thread sees.
    inline thread_local Engine * engine = nullptr;
    inline thread_local Engine * comp = nullptr;
    inline Evolver * evolver = nullptr;

    inline size_t def_rand = 250;
    inline bool verbose = false;
    inline size_t seed = 0;
    inline size_t max_executions = -1; // extremely large amount

    // Shared engine->run() iteration cap, replacing what used to be a
    // separate hardcoded constant per test (Output's MAX_RUNTIME, Add/Crc8's
    // LOOP_MAX, TicTacToe's MAX_TIC_TAC_TOE, Tic_Off's MAX_TIC_OFF) -- one
    // knob instead of five, since a test no longer has any way to know what
    // a "reasonable" cap is better than the user configuring it directly.
    inline size_t max_runtime = 100000;

    inline size_t repetitions = 0;
    inline size_t runs = 0;

    inline const char * output = "data.txt";
    inline size_t worker_threads = 8;
}

inline void Test::score_batch(Program * children, size_t n) const {
    if (State::engine->score_together(this, children, n))
        return;
    for (size_t i = 0; i < n; i++)
        children[i].score = score(children[i].code);
}
