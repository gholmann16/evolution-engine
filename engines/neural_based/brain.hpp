#pragma once
#include <vector>
#include <string>
#include <cstring>
#include <cstdlib>
#include <cstdint>
#include <format>
#include <cmath>
#include <algorithm>

struct Synapse {
    unsigned short input;
    unsigned short output;
    float multiplier;
};

struct LiveSynapse {
    float weight;
    float trace;
    unsigned short output;
};

#define OSCILLATOR_NEURONS 10     // fixed-period clock neurons, ids 0..9 (period = id+1 rounds)
#define INPUT_NEURONS 2048        // 256 bytes * 8 bits, uses the whole input buffer
#define OUTPUT_NEURONS 2048       // 256 bytes * 8 bits, bit-packed into the whole output buffer
#define SIZE (OSCILLATOR_NEURONS + INPUT_NEURONS + 4096 + OUTPUT_NEURONS)   // oscillators + in + hidden + out
#define SYNAPSES 10
#define CAPACITY (SIZE * SYNAPSES * 2)
#define INPUT_START OSCILLATOR_NEURONS             // real input bits start here, after the oscillators
#define HIDDEN_START (INPUT_START + INPUT_NEURONS) // first valid synapse target (hidden neurons begin here)
#define EXCLUDING (SIZE - OUTPUT_NEURONS)   // neurons 0..EXCLUDING propagate (oscillators + inputs + hidden)
#define THRESHOLD 0.7f
#define LEAK 0.9f
#define EQUAL_BAR 0.90f           // >= 90% shared wiring counts as "the same creature"
#define ANCESTOR_SYNAPSES (SIZE * 2)
#define RUNS 30
#define LEARN_RATE 0.05f          // max weight change per reward()
#define BASELINE_DECAY 0.8f       // how slowly the expected cost reward() compares against moves
#define MAX_WEIGHT 4.0f           // largest weight evolve() can add
#define PRUNE_BELOW 0.01f         // learned weights smaller than this are zeroed (and pruned by Lamarckian)
#define VISIBLE_OUTPUT_BYTES 16   // for now: debug/visualization tools only care about the first 16 output bytes (128 bits)

// Debug/visualization only -- one sample of a kept neuron's potential after
// a propagation round, and one synapse that fired that round.
struct NeuronSample {
    unsigned short neuron;
    float value;
};
struct FiredSynapse {
    unsigned short input;
    unsigned short output;
    float multiplier;   // sign tells a viewer excitatory (+) vs inhibitory (-)
};
struct TraceRound {
    std::vector<NeuronSample> neurons;
    std::vector<FiredSynapse> fired;
};

static_assert(SIZE >= OSCILLATOR_NEURONS + INPUT_NEURONS + OUTPUT_NEURONS, "no room for hidden neurons");
static_assert(SIZE <= 65536, "neuron indices must fit unsigned short");
static_assert(INPUT_NEURONS == 256 * 8 && OUTPUT_NEURONS == 256 * 8,
              "run() maps the full 256-byte buffers bit-per-neuron");

class Brain : public Engine {
    private:
        int capacity;

    protected:
        // xorshift64: ~3.4x faster evolve than glibc rand() (which also takes
        // a lock). Reseeded from the rand() stream at the top of evolve(), so
        // srand(seed + runs) fully determines every child -- your seeds
        // reproduce runs again. (Seeds from the old rand()-only engine map to
        // different runs; they're only comparable within one engine version.)
        uint64_t rng_state = 0x9E3779B97F4A7C15ull;
        inline uint64_t rng() {
            uint64_t x = rng_state;
            x ^= x << 13; x ^= x >> 7; x ^= x << 17;
            return rng_state = x;
        }
        inline uint32_t rng_below(uint32_t n) { return (uint32_t)(rng() % n); }
        inline float rng_unit() { return (float)(rng() >> 40) * (1.0f / 16777216.0f); } // [0,1)
        inline void rng_reseed_from_rand() {
            // |1 avoids the all-zero state, which is xorshift's fixed point
            rng_state = ((((uint64_t)rand()) << 32) ^ (uint64_t)rand()) | 1;
        }

    private:
        // scratch for equal(); reused across calls so no allocation in steady state
        std::vector<uint32_t> eq_keys;
        std::vector<uint32_t> eq_cnt;

        void reserve(int needed) {
            if (needed <= capacity) return;
            while (capacity < needed) capacity *= 2;
            synapses = (LiveSynapse *)realloc(synapses, capacity * sizeof(LiveSynapse));
        }

    protected:
        bool learning = false;   // set by learning engines (Baldwinian/Lamarckian), off for frozen hall of famers
        bool recording = false;  // Guided's replays: traces like learning, but reward() only sums into credit
        std::vector<float> credit;     // per loaded synapse, what reward() would have pushed it by over the replay
        std::vector<unsigned> fired;   // per neuron, rounds it fired over the replay
        bool tracing() const { return learning || recording; }
        bool last_fired[SIZE];
        int traced_rounds = 0;   // rounds whose traces are waiting on reward()
        float baseline = -1;     // running expected cost for this load, -1 until the first reward()
        int head[SIZE + 1];   // head[i]..tail[i] is neuron i's synapse row
        int tail[SIZE + 1];   // after load(): exact-fit CSR, tail[i] == head[i+1], head[SIZE] == count
        struct LiveSynapse * synapses;

        void clear() {
            head[SIZE] = 0;   // load() rebuilds the whole layout, so clearing is O(1)
        }

        // Inputs stay on for a whole run and weights only change in reward(), so their charge is summed once per run.
        // Their trace only depends on how many rounds each target fired, so that's counted and folded in once at the end of the run
        float input_charge[SIZE];
        size_t input_fires;
        unsigned short target_fired[SIZE];
        int input_rounds;
        bool inputs_primed;   // inputs only count as "fired last round" from a run's second round on

        void cache_inputs(const bool to_fire[SIZE]) {
            memset(input_charge, 0, sizeof(input_charge));
            memset(target_fired, 0, sizeof(target_fired));
            input_fires = 0;
            input_rounds = 0;
            inputs_primed = false;
            for (int i = INPUT_START; i < HIDDEN_START; i++)
                if (to_fire[i]) {
                    for (int s = head[i]; s < tail[i]; s++)
                        input_charge[synapses[s].output] += synapses[s].weight;
                    input_fires += tail[i] - head[i];
                }
        }

        // Same +1 / -0.5 per round fire() would have added, applied in one walk
        void fold_input_traces(const bool to_fire[SIZE]) {
            if (!tracing() || input_rounds == 0)
                return;
            for (int i = INPUT_START; i < HIDDEN_START; i++)
                if (to_fire[i])
                    for (int s = head[i]; s < tail[i]; s++)
                        synapses[s].trace += 1.5f * target_fired[synapses[s].output] - 0.5f * input_rounds;
        }

        // Eligibility trace, folded into the propagation walk: a synapse whose source fired last round gets +1 if its target
        // fires this round, -0.5 if not. to_fire is already decided by leak(), so one pass can trace and propagate.
        // Weights only change when reward() says whether those runs went well
        size_t fire(float neuron[SIZE], bool to_fire[SIZE]) {
            size_t fires = 0;
            for (int i = 0; i < EXCLUDING; i++) {
                // Inputs are handled densely at their slot, so a hidden neuron firing this round still resets after receiving their charge
                if (i == INPUT_START) {
                    for (int n = HIDDEN_START; n < SIZE; n++)
                        neuron[n] += input_charge[n];
                    fires += input_fires;
                    if (recording)
                        for (int n = INPUT_START; n < HIDDEN_START; n++)
                            fired[n] += to_fire[n];
                    if (tracing() && inputs_primed) {
                        for (int n = HIDDEN_START; n < SIZE; n++)
                            target_fired[n] += to_fire[n];
                        input_rounds++;
                    }
                    inputs_primed = true;
                    i = HIDDEN_START - 1;
                    continue;
                }
                const bool learn = tracing() && last_fired[i];
                if (to_fire[i] || learn) {
                    const int h = head[i], t = tail[i];
                    for (int synapse = h; synapse < t; synapse++) {
                        if (learn)
                            synapses[synapse].trace += to_fire[synapses[synapse].output] ? 1.0f : -0.5f;
                        if (to_fire[i])
                            neuron[synapses[synapse].output] += synapses[synapse].weight;
                    }
                    if (to_fire[i]) {
                        neuron[i] = THRESHOLD - 1.0f;
                        fires += t - h;
                        if (recording)
                            fired[i]++;
                    }
                }
            }
            if (tracing()) {
                memcpy(last_fired, to_fire, sizeof(last_fired));
                traced_rounds++;
            }
            return fires;
        }

        void leak(float * __restrict neuron, bool * __restrict to_fire) {
            for (int i = HIDDEN_START; i < SIZE; i++) {
                neuron[i] *= LEAK;
                to_fire[i] = neuron[i] >= THRESHOLD;
            }
        }

        // Oscillator k (0-indexed here, "Oscillator k+1" in the GUI) fires on
        // a fixed period instead of accumulating potential like every other
        // neuron -- period k+1 rounds, 1-indexed round count, so oscillator 0
        // fires every round and oscillator 9 fires every 10th.
        void tick_oscillators(bool * to_fire, int round_number) {
            for (int k = 0; k < OSCILLATOR_NEURONS; k++)
                to_fire[k] = (round_number % (k + 1)) == 0;
        }

        void noise(float neuron[SIZE]) {
            return;
            for (int i = HIDDEN_START; i < SIZE; i++) {
                neuron[i] += -0.05f + rng_unit() * 0.1f;
            }
        }

    public:
        // "Super random" wiring, with one guardrail: every input neuron (and
        // every oscillator) gets at least one outgoing synapse. Purely random
        // sparse wiring leaves many inputs disconnected, and a dead input
        // gives evolution zero gradient to ever discover it. The guardrail
        // costs nothing and only adds randomness (the target and weight are
        // still random). Delete the first two loops if you want pure chaos.
        // Uses rand() directly: called once at startup, so speed is
        // irrelevant and it stays on your srand() stream for determinism.
        void * ancestor_prog() override {
            std::string * new_prog = new std::string();
            new_prog->reserve(ANCESTOR_SYNAPSES * sizeof(Synapse));

            for (int i = 0; i < OSCILLATOR_NEURONS; i++) {
                Synapse s = {
                    .input = static_cast<unsigned short>(i),
                    .output = static_cast<unsigned short>(HIDDEN_START + rand() % (SIZE - HIDDEN_START)),
                    .multiplier = -2.0f + 4.0f * (float)rand() / RAND_MAX,
                };
                new_prog->append(reinterpret_cast<const char*>(&s), sizeof(Synapse));
            }
            for (int i = 0; i < INPUT_NEURONS; i++) {
                Synapse s = {
                    .input = static_cast<unsigned short>(INPUT_START + i),
                    .output = static_cast<unsigned short>(HIDDEN_START + rand() % (SIZE - HIDDEN_START)),
                    .multiplier = -2.0f + 4.0f * (float)rand() / RAND_MAX,
                };
                new_prog->append(reinterpret_cast<const char*>(&s), sizeof(Synapse));
            }
            for (int i = OSCILLATOR_NEURONS + INPUT_NEURONS; i < ANCESTOR_SYNAPSES; i++) {
                Synapse s = {
                    .input = static_cast<unsigned short>(rand() % EXCLUDING),                       // any propagating neuron
                    .output = static_cast<unsigned short>(HIDDEN_START + rand() % (SIZE - HIDDEN_START)), // any non-input, non-oscillator neuron
                    .multiplier = -2.0f + 4.0f * (float)rand() / RAND_MAX,
                };
                new_prog->append(reinterpret_cast<const char*>(&s), sizeof(Synapse));
            }
            return new_prog;
        }

        // Two-pass counting-sort build: O(n) for any genome. Replaces the
        // add_synapse path, which shifted all downstream data every time a
        // 10-slot block overflows (O(n * SIZE) on evolved genomes).
        void load(const void * code) {
            const std::string& code_ref = *reinterpret_cast<const std::string*>(code);
            size_t count = code_ref.size() / sizeof(Synapse);
            const Synapse * data = reinterpret_cast<const Synapse*>(code_ref.data());

            reserve((int)count);

            // pass 1: count synapses per input neuron, prefix-sum in place.
            // The last prefix-sum step leaves head[SIZE] == count (every
            // synapse lands in exactly one of head[1..SIZE], and the sweep
            // folds them all into the final slot) -- reward depends on it.
            memset(head, 0, sizeof(head));
            for (size_t i = 0; i < count; i++)
                head[data[i].input + 1]++;          // count into next slot
            for (int i = 0; i < SIZE; i++) {
                head[i + 1] += head[i];             // prefix sum in place
                tail[i] = head[i];                  // cursor for pass 2
            }

            // pass 2: place
            for (size_t i = 0; i < count; i++) {
                int at = tail[data[i].input]++;
                synapses[at].weight = data[i].multiplier;
                synapses[at].output = data[i].output;
                synapses[at].trace = 0;
            }
            traced_rounds = 0;
            baseline = -1;
            if (recording) {
                learning = false;   // frozen replay: no weight changes, no Lamarckian write-back
                credit.resize(count);
            }
        }

        // Normalized so every test's cost scale gives an advantage in [-1, 1]; the first reward only sets the baseline
        static float reward_step(float & baseline, int traced_rounds, float cost) {
            float advantage = baseline < 0 ? 0 : std::clamp((baseline - cost) / std::max(baseline, 1e-3f), -1.0f, 1.0f);
            baseline = baseline < 0 ? cost : BASELINE_DECAY * baseline + (1 - BASELINE_DECAY) * cost;
            return LEARN_RATE * advantage / traced_rounds;   // trace / traced_rounds is in [-0.5, 1]
        }

        // Multiplicative keeps the sign. Below PRUNE_BELOW it snaps to 0 and stays dead instead of decaying into slow denormals
        static float learned(float weight, float step, float trace) {
            float w = weight * (1 + step * trace);
            return std::fabs(w) < PRUNE_BELOW ? 0 : std::clamp(w, -MAX_WEIGHT, MAX_WEIGHT);
        }

        // Reward-modulated update: better than this load's running expected cost strengthens synapses with a positive trace
        // and weakens negative ones, worse does the opposite. Only touches real synapses (head[SIZE] == exact count after load)
        void reward(float cost) override {
            if (!tracing() || traced_rounds == 0)
                return;
            const float step = reward_step(baseline, traced_rounds, cost);
            const int n = head[SIZE];
            for (int i = 0; i < n; i++) {
                if (recording)
                    credit[i] += step * synapses[i].trace;
                else
                    synapses[i].weight = learned(synapses[i].weight, step, synapses[i].trace);
                synapses[i].trace = 0;
            }
            traced_rounds = 0;
        }

        void evolve(const void * parent, void * child, size_t randomness) override {
            rng_reseed_from_rand();   // ties this child to the srand() stream

            const std::string& parent_ref = *reinterpret_cast<const std::string *>(parent);
            std::string& child_ref = *reinterpret_cast<std::string*>(child);
            const Synapse * data = reinterpret_cast<const Synapse*>(parent_ref.data());
            size_t count = parent_ref.size() / sizeof(Synapse);
            child_ref.clear();
            child_ref.reserve(parent_ref.size() + parent_ref.size() / 8);   // avoid regrowth on append

            float diff = randomness / 1000.0f;
            // below count, or the add branch's i-- re-rolls forever
            int changes = std::min<int>(rng_below((uint32_t)std::pow(count, 0.9 - diff) + 1), (int)count - 1);
            for (size_t i = 0; i < count; i++) {
                int chance = (int)rng_below((uint32_t)count);
                struct Synapse addition;
                if (chance < changes) { // add
                    float limit = chance % 4 + 1;
                    if (rng() & 1) {
                        addition = (Synapse) {
                            .input = data[rng_below((uint32_t)count)].input, // make sure input exists, weight towards active
                            .output = static_cast<unsigned short>(HIDDEN_START + rng_below(SIZE - HIDDEN_START)),
                            .multiplier = -limit + rng_unit() * (2 * limit),
                        };
                    }
                    else {
                        addition = (Synapse) {
                            .input = static_cast<unsigned short>(rng_below(EXCLUDING)),
                            .output = data[rng_below((uint32_t)count)].output, // make sure output exists, weight towards active
                            .multiplier = -limit + rng_unit() * (2 * limit),
                        };
                    }
                    i--; // i-- to run again
                }
                else if (chance < changes * 2) // delete
                    continue;
                else // modify
                    addition = data[i];

                switch(rng_below((uint32_t)randomness)) {
                    case 0: case 4: addition.multiplier *= 0.975f + rng_unit() * 0.05f; break;
                    case 1: case 5: addition.multiplier *= 0.925f + rng_unit() * 0.15f; break;
                    case 2: case 6: addition.multiplier *= 0.875f + rng_unit() * 0.25f; break;
                    case 3: case 7: addition.multiplier *= 0.825f + rng_unit() * 0.35f; break;
                }
                child_ref.append(reinterpret_cast<const char*>(&addition), sizeof(Synapse));
            }
        }

    public:
        size_t run(char input[256], char output[256], size_t max) override {
            size_t fires = 0;
            float neuron[SIZE] = {0};
            bool to_fire[SIZE] = {0};
            memset(last_fired, 0, sizeof(last_fired));
            rng_state = 0x9E3779B97F4A7C15ull;   // same noise every run; evolve() reseeds its own stream anyway

            // all 256 input bytes -> 2048 input neurons, MSB first
            for (int position = 0; position < 256; position++) {
                unsigned char byte = (unsigned char)input[position];
                for (int bit = 0; bit < 8; bit++)
                    to_fire[INPUT_START + position * 8 + bit] = (byte >> (7 - bit)) & 1;
            }
            cache_inputs(to_fire);

            for (int count = 0; count < RUNS; count++) {
                tick_oscillators(to_fire, count + 1);
                leak(neuron, to_fire);
                noise(neuron);
                fires += fire(neuron, to_fire);
                if (fires > max) {
                    fold_input_traces(to_fire);
                    return max;   // note: output buffer left untouched, as before
                }
            }
            fold_input_traces(to_fire);

            // 2048 output neurons -> all 256 output bytes, MSB first,
            // mirroring the input encoding. Bit set = neuron at/above
            // threshold. (Replaces the old argmax -> single char, which
            // silently wrapped once there were more than 256 output neurons.)
            for (int position = 0; position < 256; position++) {
                unsigned char byte = 0;
                for (int bit = 0; bit < 8; bit++)
                    if (neuron[EXCLUDING + position * 8 + bit] >= THRESHOLD)
                        byte |= 128 >> bit;
                output[position] = (char)byte;
            }
            return fires;
        }

        std::string debug(const void * code) override {
            const std::string& code_ref = *reinterpret_cast<const std::string*>(code);
            size_t count = code_ref.size() / sizeof(Synapse);
            const Synapse * data = reinterpret_cast<const Synapse*>(code_ref.data());
            std::string output;
            for (size_t i = 0; i < count; i++) {
                output += std::format("{{{}, {}, {:.9g}}},\n", data[i].input, data[i].output, data[i].multiplier);
            }
            return output;
        }

        // Every "{input, output, multiplier}" in debug()'s text, in order
        void * parse(const std::string & text) override {
            std::string * genome = new std::string();
            for (size_t at = text.find('{'); at != std::string::npos; at = text.find('{', at + 1)) {
                const char * p = text.c_str() + at + 1;
                char * end;
                unsigned long input = strtoul(p, &end, 10);
                bool ok = end != p && *end == ',';
                unsigned long output = ok ? strtoul(p = end + 1, &end, 10) : 0;
                ok = ok && end != p && *end == ',';
                float multiplier = ok ? strtof(p = end + 1, &end) : 0;
                ok = ok && end != p && std::isfinite(multiplier) && input < EXCLUDING && output >= HIDDEN_START && output < SIZE;
                if (!ok) {
                    delete genome;
                    return nullptr;
                }
                Synapse s = {(unsigned short)input, (unsigned short)output, multiplier};
                genome->append(reinterpret_cast<const char *>(&s), sizeof(Synapse));
            }
            if (genome->empty()) {
                delete genome;
                return nullptr;
            }
            return genome;
        }

        // Backward-reachability slice from the first VISIBLE_OUTPUT_BYTES
        // output bytes: kept[n] means a synapse can still influence one of
        // those bytes, directly or through some chain of other synapses.
        // Anything not marked is dead wiring as far as that output slice is
        // concerned (an unreachable output neuron, or a hidden neuron whose
        // every downstream path dead-ends). Only an output neuron that's
        // actually wired to seeds the pass -- an output nothing targets, or
        // an oscillator nothing downstream of it reaches, stays unkept and
        // never shows up in the node view. Repeated full passes rather than
        // a real adjacency-list BFS -- genomes here are thousands of
        // synapses, not millions, and this only runs on-demand for one
        // genome at a time (debug view / node view), never in the hot loop.
        std::vector<bool> reachable_from_outputs(const Synapse * data, size_t count, int visible_bytes) {
            std::vector<bool> kept(SIZE, false);
            int visible_neurons = std::min(visible_bytes * 8, OUTPUT_NEURONS);
            for (size_t i = 0; i < count; i++) {
                unsigned short out = data[i].output;
                if (out >= EXCLUDING && out < EXCLUDING + visible_neurons)
                    kept[out] = true;
            }

            bool changed = true;
            while (changed) {
                changed = false;
                for (size_t i = 0; i < count; i++) {
                    if (kept[data[i].output] && !kept[data[i].input]) {
                        kept[data[i].input] = true;
                        changed = true;
                    }
                }
            }
            return kept;
        }

        // The structural pruned edge list (same "kept" filter as clean_debug),
        // for callers that want actual Synapse data instead of formatted
        // text -- e.g. a GUI node view drawing the static wiring once, then
        // overlaying per-round firing from trace() on top of it.
        std::vector<Synapse> clean_synapses(const void * code) {
            const std::string& code_ref = *reinterpret_cast<const std::string*>(code);
            size_t count = code_ref.size() / sizeof(Synapse);
            const Synapse * data = reinterpret_cast<const Synapse*>(code_ref.data());
            std::vector<bool> kept = reachable_from_outputs(data, count, VISIBLE_OUTPUT_BYTES);

            std::vector<Synapse> output;
            for (size_t i = 0; i < count; i++)
                if (kept[data[i].output])
                    output.push_back(data[i]);
            return output;
        }

        std::string clean_debug(const void * code) override {
            std::string output;
            for (const Synapse & s : clean_synapses(code))
                output += std::format("{{{}, {}, {:.9g}}},\n", s.input, s.output, s.multiplier);
            return output;
        }

        // Debug/visualization only: runs the same propagation as run(), but
        // records the potential of every kept neuron and which kept
        // synapses fired, one entry per round -- so a GUI can play back
        // "how it comes up with ideas" instead of only seeing the final
        // output.
        std::vector<TraceRound> trace(const void * code, char input[256]) {
            load(code);
            const std::string& code_ref = *reinterpret_cast<const std::string*>(code);
            size_t count = code_ref.size() / sizeof(Synapse);
            const Synapse * data = reinterpret_cast<const Synapse*>(code_ref.data());
            std::vector<bool> kept = reachable_from_outputs(data, count, VISIBLE_OUTPUT_BYTES);

            float neuron[SIZE] = {0};
            bool to_fire[SIZE] = {0};
            memset(last_fired, 0, sizeof(last_fired));
            for (int position = 0; position < 256; position++) {
                unsigned char byte = (unsigned char)input[position];
                for (int bit = 0; bit < 8; bit++)
                    to_fire[INPUT_START + position * 8 + bit] = (byte >> (7 - bit)) & 1;
            }
            cache_inputs(to_fire);

            std::vector<TraceRound> rounds;
            rounds.reserve(RUNS + 1);

            // Round 0 is the resting state before any propagation -- nothing
            // fired, every kept neuron at 0 -- so playback has a true start
            // to open (and rewind) on instead of beginning mid-execution.
            TraceRound initial;
            for (int n = 0; n < SIZE; n++)
                if (kept[n])
                    initial.neurons.push_back({(unsigned short)n, neuron[n]});
            rounds.push_back(std::move(initial));

            for (int r = 0; r < RUNS; r++) {
                tick_oscillators(to_fire, r + 1);
                leak(neuron, to_fire);
                noise(neuron);

                TraceRound round;
                for (int i = 0; i < EXCLUDING; i++) {
                    if (to_fire[i] && kept[i]) {
                        const int h = head[i], t = tail[i];
                        for (int s = h; s < t; s++)
                            if (kept[synapses[s].output])
                                round.fired.push_back({(unsigned short)i, synapses[s].output, synapses[s].weight});
                    }
                }

                fire(neuron, to_fire);

                for (int n = 0; n < SIZE; n++)
                    if (kept[n])
                        round.neurons.push_back({(unsigned short)n, neuron[n]});

                rounds.push_back(std::move(round));
            }
            return rounds;
        }

        std::string compile(const void * code) override {
            return "";   // was `return NULL` -- UB when constructing std::string
        }

        // Fuzzy DNA equality: two genomes are "equal" when >= EQUAL_BAR of
        // their wiring (multiset of input->output pairs) is shared, measured
        // against the LARGER genome. Weights are deliberately ignored: your
        // mutation scales nearly every weight every generation, so any
        // weight-sensitive comparison would declare everything unique and
        // the diversity mechanism in Squarelite::sort() would never trigger.
        // Side effect you want anyway: hall-of-fame repetition counting now
        // treats weight-drifted rediscoveries of the same wiring as repeats.
        // Cost: O(n) per call via a reused open-addressing table.
        bool equal(const void * first, const void * second) override {
            const std::string& A = *reinterpret_cast<const std::string*>(first);
            const std::string& B = *reinterpret_cast<const std::string*>(second);
            const size_t n1 = A.size() / sizeof(Synapse);
            const size_t n2 = B.size() / sizeof(Synapse);
            if (n1 == 0 || n2 == 0)
                return n1 == n2;

            const size_t mx = std::max(n1, n2);
            // matches can't exceed the smaller genome, so a size gap alone
            // can break the bar -- this rejects most pairs with zero work
            if ((float)std::min(n1, n2) < EQUAL_BAR * (float)mx)
                return false;

            const Synapse * a = reinterpret_cast<const Synapse*>(A.data());
            const Synapse * b = reinterpret_cast<const Synapse*>(B.data());

            size_t cap = 16;
            while (cap < n1 * 2) cap <<= 1;
            const size_t mask = cap - 1;
            const uint32_t EMPTY = 0xFFFFFFFFu;   // input==output==0xFFFF impossible: SIZE < 0xFFFF
            eq_keys.assign(cap, EMPTY);
            eq_cnt.assign(cap, 0);

            auto probe = [&](uint32_t key) -> size_t {
                size_t s = (key * 2654435761u) & mask;
                while (eq_keys[s] != EMPTY && eq_keys[s] != key)
                    s = (s + 1) & mask;
                return s;
            };

            for (size_t i = 0; i < n1; i++) {
                const uint32_t key = ((uint32_t)a[i].input << 16) | a[i].output;
                const size_t s = probe(key);
                eq_keys[s] = key;
                eq_cnt[s]++;
            }
            size_t matches = 0;
            for (size_t i = 0; i < n2; i++) {
                const uint32_t key = ((uint32_t)b[i].input << 16) | b[i].output;
                const size_t s = probe(key);
                if (eq_keys[s] == key && eq_cnt[s] > 0) {
                    eq_cnt[s]--;
                    matches++;
                }
            }
            return (float)matches >= EQUAL_BAR * (float)mx;
        }

        size_t size(const void * code) {
            const std::string& code_ref = *reinterpret_cast<const std::string*>(code);
            return code_ref.size() / sizeof(Synapse);
        }

        void copy_into(const void * parent, void * child) {
            const std::string& parent_ref = *reinterpret_cast<const std::string*>(parent);
            std::string& child_ref = *reinterpret_cast<std::string*>(child);
            child_ref = parent_ref;
        }

        Brain() {
            trainable = true;
            capacity = CAPACITY;
            synapses = (struct LiveSynapse *)malloc(sizeof(LiveSynapse) * capacity);
            memset(head, 0, sizeof(head));
            memset(tail, 0, sizeof(tail));
        }

        ~Brain() {
            free(synapses);
        }
};
