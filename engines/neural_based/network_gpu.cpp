#include <unordered_map>
#include "metal.hpp"

#define GPU_STR_(x) #x
#define GPU_STR(x) GPU_STR_(x)
#define GPU_THREADS 256    // per run
#define GPU_CHUNK 65536    // runs per dispatch

// One threadgroup of GPU_THREADS per run, each thread keeping its own targets' potentials in registers. Each target neuron
// pulls its incoming synapses in the order Brain::fire() pushes them, so every float sum rounds the same way: a hidden neuron
// that fires resets mid-round, keeping only charge from higher-numbered sources. Like Brain::cache_inputs(), input charge is
// summed once per run, so a target's input synapses sit at the end of its list and rounds only walk oscillators and hidden ones.
// run_learning also keeps fire()'s eligibility traces, where the slot has them. Traces are sums of 1 and -0.5, so exact in any order
static const char * network_kernel =
    "#include <metal_stdlib>\n"
    "using namespace metal;\n"
    "#define OSC " GPU_STR(OSCILLATOR_NEURONS) "\n"
    "#define IN_START " GPU_STR(INPUT_START) "\n"
    "#define INPUTS " GPU_STR(INPUT_NEURONS) "\n"
    "#define HIDDEN_START " GPU_STR(HIDDEN_START) "\n"
    "#define EXCLUDING " GPU_STR(EXCLUDING) "\n"
    "#define NEURONS " GPU_STR(SIZE) "\n"
    "#define ROUNDS " GPU_STR(RUNS) "\n"
    "#define THRESHOLD " GPU_STR(THRESHOLD) "\n"
    "#define LEAK " GPU_STR(LEAK) "\n"
    "#define THREADS " GPU_STR(GPU_THREADS) "\n"
    R"(
#define TARGETS (NEURONS - HIDDEN_START)
#define HIDDEN (EXCLUDING - HIDDEN_START)
#define PER (TARGETS / THREADS)          // targets per thread: thread t owns t, t + THREADS, ...
#define HIDDEN_PER (HIDDEN / THREADS)    // the first HIDDEN_PER of them are hidden, the rest outputs
static_assert(TARGETS % THREADS == 0 && HIDDEN % THREADS == 0 && INPUTS / 8 == THREADS, "thread layout");
struct Slot { uint offsets, outdeg, src, weight, trace; };
struct Run { uint slot, pad; ulong max; };

// Brain::fold_input_traces(): +1 for each round from the second on that the target fired, -0.5 for each it didn't
void fold_inputs(device const uint * off, device const ushort * src, device float * trace, threadgroup uchar * in,
                 thread uchar * target_fired, uint ran, uint tid) {
    if (ran < 2)
        return;
    for (uint k = 0; k < PER; k++) {
        uint n = tid + k * THREADS, i = off[n], b = off[n + 1];
        while (i < b && (src[i] < IN_START || src[i] >= HIDDEN_START))
            i++;
        float add = 1.5f * target_fired[k] - 0.5f * (ran - 1);
        for (; i < b; i++) {
            uint j = src[i] - IN_START;
            if ((in[j >> 3] >> (7 - (j & 7))) & 1)
                trace[i] += add;
        }
    }
}

// firing[n]: bit 0 = hidden neuron n fires this round, bit 1 = it fired last round.
// sums[round & 1] adds up this round's hidden fires, and is cleared a round ahead so one barrier covers it
template <bool LEARN>
void network(device uint * arena, device const Slot * slots, device const Run * runs, device const uchar * inputs,
             device uchar * outputs, device ulong * fires, device uint * rounds,
             threadgroup uchar * firing, threadgroup uchar * in, threadgroup atomic_uint * sums, uint id, uint tid) {
    Run run = runs[id];
    Slot slot = slots[run.slot];
    device const uint * off = arena + slot.offsets;
    device const uint * outdeg = arena + slot.outdeg;
    device const ushort * src = (device const ushort *)(arena + slot.src);
    device const float * w = (device const float *)(arena + slot.weight);
    device float * trace = (device float *)(arena + slot.trace);
    const bool learn = LEARN && slot.trace != 0;

    float pot[PER];
    for (uint k = 0; k < PER; k++)
        pot[k] = 0.0f;
    in[tid] = inputs[id * 256 + tid];
    for (uint k = 0; k < HIDDEN_PER; k++)
        firing[tid + k * THREADS] = 0;
    if (tid == 0)
        for (uint i = 0; i < 3; i++)
            atomic_store_explicit(&sums[i], 0, memory_order_relaxed);
    uint osc_deg[OSC];
    for (uint k = 0; k < OSC; k++)
        osc_deg[k] = outdeg[k];
    threadgroup_barrier(mem_flags::mem_threadgroup);

    uint local = 0;
    for (uint b = 0; b < 8; b++)
        if ((in[tid] >> (7 - b)) & 1)
            local += outdeg[IN_START + tid * 8 + b];
    atomic_fetch_add_explicit(&sums[2], local, memory_order_relaxed);
    threadgroup_barrier(mem_flags::mem_threadgroup);
    const uint input_fires = atomic_load_explicit(&sums[2], memory_order_relaxed);
    ulong total = 0;

    float charge[PER];
    uchar target_fired[PER];
    for (uint k = 0; k < PER; k++) {
        uint n = tid + k * THREADS, i = off[n], b = off[n + 1];
        while (i < b && (src[i] < IN_START || src[i] >= HIDDEN_START))
            i++;
        float c = 0.0f;
        for (; i < b; i++) {
            uint j = src[i] - IN_START;
            if ((in[j >> 3] >> (7 - (j & 7))) & 1)
                c += w[i];
        }
        charge[k] = c;
        target_fired[k] = 0;
    }

    for (uint round = 1; round <= ROUNDS; round++) {
        threadgroup_barrier(mem_flags::mem_threadgroup);
        // leak(): decay, then decide who fires this round
        local = 0;
        for (uint k = 0; k < PER; k++) {
            float v = pot[k] * LEAK;
            pot[k] = v;
            if (k < HIDDEN_PER) {
                uint n = tid + k * THREADS;
                bool f = v >= THRESHOLD;
                firing[n] = (firing[n] << 1 & 2) | f;
                if (f)
                    local += outdeg[HIDDEN_START + n];
            }
        }
        atomic_fetch_add_explicit(&sums[round & 1], local, memory_order_relaxed);
        if (tid == 0)
            atomic_store_explicit(&sums[(round + 1) & 1], 0, memory_order_relaxed);
        threadgroup_barrier(mem_flags::mem_threadgroup);
        uint osc = 0;
        for (uint k = 0; k < OSC; k++)
            if (round % (k + 1) == 0)
                osc += osc_deg[k];
        total += (ulong)input_fires + osc + atomic_load_explicit(&sums[round & 1], memory_order_relaxed);
        const bool capped = total > run.max;
        // Brain::run() stops after the round that goes over max, so a learning run still traces that round
        if (capped && !learn) {
            if (tid == 0)
                fires[id] = ~0ul;
            return;
        }

        // fire(): oscillators, then the inputs' summed charge, then hidden sources in order
        for (uint k = 0; k < PER; k++) {
            uint n = tid + k * THREADS;
            uint i = off[n], b = off[n + 1];
            float v = pot[k];
            bool target = v >= THRESHOLD;
            bool reset = k < HIDDEN_PER && target;
            if (learn) {
                float d = target ? 1.0f : -0.5f;
                if (round > 1)
                    target_fired[k] += target;
                if (reset)
                    v = THRESHOLD - 1.0f;
                for (; i < b && src[i] < IN_START; i++) {
                    if (round > 1 && (round - 1) % (src[i] + 1) == 0)
                        trace[i] += d;
                    if (!reset && round % (src[i] + 1) == 0)
                        v += w[i];
                }
                if (!reset)
                    v += charge[k];
                for (; i < b && src[i] >= HIDDEN_START; i++) {
                    uchar f = firing[src[i] - HIDDEN_START];
                    if (f & 2)
                        trace[i] += d;
                    if ((f & 1) && (!reset || src[i] > HIDDEN_START + n))
                        v += w[i];
                }
            }
            else if (reset) {
                v = THRESHOLD - 1.0f;
                for (; i < b && src[i] < IN_START; i++)
                    ;
                for (; i < b && src[i] >= HIDDEN_START; i++)
                    if (src[i] > HIDDEN_START + n && (firing[src[i] - HIDDEN_START] & 1))
                        v += w[i];
            }
            else {
                for (; i < b && src[i] < IN_START; i++)
                    if (round % (src[i] + 1) == 0)
                        v += w[i];
                v += charge[k];
                for (; i < b && src[i] >= HIDDEN_START; i++)
                    if (firing[src[i] - HIDDEN_START] & 1)
                        v += w[i];
            }
            pot[k] = v;
        }
        if (LEARN && capped) {
            fold_inputs(off, src, trace, in, target_fired, round, tid);
            if (tid == 0) {
                fires[id] = ~0ul;
                rounds[id] = round;
            }
            return;
        }
    }
    if (learn)
        fold_inputs(off, src, trace, in, target_fired, ROUNDS, tid);
    // Output bits go through firing[], free again once every thread is past the last round
    threadgroup_barrier(mem_flags::mem_threadgroup);
    for (uint k = HIDDEN_PER; k < PER; k++)
        firing[tid + k * THREADS - HIDDEN] = pot[k] >= THRESHOLD;
    threadgroup_barrier(mem_flags::mem_threadgroup);
    uchar byte = 0;
    for (uint bit = 0; bit < 8; bit++)
        if (firing[tid * 8 + bit])
            byte |= 128 >> bit;
    outputs[id * 256 + tid] = byte;
    if (tid == 0) {
        fires[id] = total;
        if (LEARN)
            rounds[id] = ROUNDS;
    }
}

#define SHARED threadgroup uchar firing[HIDDEN]; threadgroup uchar in[256]; threadgroup atomic_uint sums[3];

[[max_total_threads_per_threadgroup(THREADS)]]
kernel void run_network(device uint * arena [[buffer(0)]], device const Slot * slots [[buffer(1)]],
                        device const Run * runs [[buffer(2)]], device const uchar * inputs [[buffer(3)]],
                        device uchar * outputs [[buffer(4)]], device ulong * fires [[buffer(5)]],
                        uint id [[threadgroup_position_in_grid]], uint tid [[thread_position_in_threadgroup]]) {
    SHARED
    network<false>(arena, slots, runs, inputs, outputs, fires, nullptr, firing, in, sums, id, tid);
}

// rounds[id]: how many rounds ran, which reward() divides by
[[max_total_threads_per_threadgroup(THREADS)]]
kernel void run_learning(device uint * arena [[buffer(0)]], device const Slot * slots [[buffer(1)]],
                         device const Run * runs [[buffer(2)]], device const uchar * inputs [[buffer(3)]],
                         device uchar * outputs [[buffer(4)]], device ulong * fires [[buffer(5)]], device uint * rounds [[buffer(6)]],
                         uint id [[threadgroup_position_in_grid]], uint tid [[thread_position_in_threadgroup]]) {
    SHARED
    network<true>(arena, slots, runs, inputs, outputs, fires, rounds, firing, in, sums, id, tid);
}
)";

// A genome laid out per target neuron, as word offsets into a GPU arena. trace is 0 for slots that don't learn
struct GpuSlot { uint32_t offsets, outdeg, src, weight, trace; };

// Where load()'s CSR order puts each synapse in a GpuSlot, for writing learned weights back into the genome
struct GpuBack { unsigned short input, output; uint32_t at; };

inline size_t gpu_words(size_t synapses, bool learn) {
    return (SIZE - HIDDEN_START) + 1 + EXCLUDING + (synapses + 1) / 2 + synapses * (learn ? 2 : 1);
}

// Lays a genome out at word `at`, in the order fire() adds to each target: by source, genome order within a source, except
// that inputs go last since the kernel sums them once per run
inline GpuSlot gpu_layout(uint32_t * arena, uint32_t at, const std::string & genome, bool learn, std::vector<GpuBack> * back = nullptr) {
    const Synapse * d = reinterpret_cast<const Synapse *>(genome.data());
    const size_t m = genome.size() / sizeof(Synapse), targets = SIZE - HIDDEN_START;
    GpuSlot s;
    s.offsets = at;
    s.outdeg = s.offsets + targets + 1;
    s.src = s.outdeg + EXCLUDING;
    s.weight = s.src + (uint32_t)((m + 1) / 2);
    s.trace = learn ? s.weight + (uint32_t)m : 0;
    uint32_t * off = arena + s.offsets, * outdeg = arena + s.outdeg;
    uint16_t * src = (uint16_t *)(arena + s.src);
    float * w = (float *)(arena + s.weight);
    memset(off, 0, (targets + 1) * 4);
    memset(outdeg, 0, EXCLUDING * 4);

    std::vector<uint32_t> start(SIZE + 1, 0), by_source(m);
    for (size_t i = 0; i < m; i++)
        start[d[i].input + 1]++;
    for (int i = 0; i < SIZE; i++)
        start[i + 1] += start[i];
    for (size_t i = 0; i < m; i++)
        by_source[start[d[i].input]++] = i;

    auto fires = [&](const Synapse & x) { return x.input < EXCLUDING && x.output >= HIDDEN_START && x.output < SIZE; };
    for (size_t i = 0; i < m; i++) {
        if (d[i].input < EXCLUDING)
            outdeg[d[i].input]++;
        if (fires(d[i]))
            off[d[i].output - HIDDEN_START + 1]++;
    }
    for (size_t t = 0; t < targets; t++)
        off[t + 1] += off[t];
    std::vector<uint32_t> cursor(off, off + targets), pos(m);
    auto is_input = [](const Synapse & x) { return x.input >= INPUT_START && x.input < HIDDEN_START; };
    for (bool inputs : {false, true})
        for (uint32_t i : by_source)
            if (fires(d[i]) && is_input(d[i]) == inputs) {
                pos[i] = cursor[d[i].output - HIDDEN_START]++;
                src[pos[i]] = d[i].input;
                w[pos[i]] = d[i].multiplier;
            }
    if (back) {
        back->clear();
        for (uint32_t i : by_source)
            if (fires(d[i]))
                back->push_back({d[i].input, d[i].output, pos[i]});
    }
    if (learn)
        memset(arena + s.trace, 0, off[targets] * 4);
    return s;
}

// Network whose batches run on the GPU (Metal), with the same results as Network::run. Single runs stay on the CPU
class NetworkGPU : public Network {
    private:
        struct Run { uint32_t slot, pad; uint64_t max; };

        Gpu * gpu = nullptr;
        bool tried = false;
        std::unordered_map<const void *, uint32_t> uploaded;
        std::vector<GpuSlot> slots;
        size_t used = 0;   // arena words

        uint32_t upload(const void * code) {
            auto [it, fresh] = uploaded.try_emplace(code, (uint32_t)slots.size());
            if (!fresh)
                return it->second;
            const std::string & genome = *reinterpret_cast<const std::string *>(code);
            size_t words = gpu_words(genome.size() / sizeof(Synapse), false);
            slots.push_back(gpu_layout((uint32_t *)gpu->buffer(0, (used + words) * 4), (uint32_t)used, genome, false));
            used += words;
            return it->second;
        }

    public:
        bool batches() const override { return true; }

        void batch_begin() override {
            uploaded.clear();
            slots.clear();
            used = 0;
        }

        void run_batch(BatchRun * runs, size_t n) override {
            if (!tried) {
                tried = true;
                gpu = Gpu::make(network_kernel, "run_network", GPU_THREADS);
            }
            if (!gpu)   // no Metal device: same runs on the CPU
                return Network::run_batch(runs, n);
            for (size_t first = 0; first < n; first += GPU_CHUNK) {
                size_t k = std::min<size_t>(GPU_CHUNK, n - first);
                std::vector<uint32_t> slot_of(k);
                for (size_t i = 0; i < k; i++)
                    slot_of[i] = upload(runs[first + i].code);
                memcpy(gpu->buffer(1, slots.size() * sizeof(GpuSlot)), slots.data(), slots.size() * sizeof(GpuSlot));
                Run * r = (Run *)gpu->buffer(2, k * sizeof(Run));
                char * in = (char *)gpu->buffer(3, k * 256);
                char * out = (char *)gpu->buffer(4, k * 256);
                uint64_t * f = (uint64_t *)gpu->buffer(5, k * sizeof(uint64_t));
                for (size_t i = 0; i < k; i++) {
                    r[i] = {slot_of[i], 0, runs[first + i].max};
                    memcpy(in + i * 256, runs[first + i].input, 256);
                }
                gpu->run(k);
                for (size_t i = 0; i < k; i++) {
                    BatchRun & b = runs[first + i];
                    if (f[i] == ~0ull)
                        b.fires = b.max;
                    else {
                        b.fires = f[i];
                        memcpy(b.output, out + i * 256, 256);
                    }
                }
            }
        }

        ~NetworkGPU() { delete gpu; }
};
