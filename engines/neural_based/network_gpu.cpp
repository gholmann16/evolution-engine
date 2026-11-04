#include <unordered_map>
#include "metal.hpp"

#define GPU_STR_(x) #x
#define GPU_STR(x) GPU_STR_(x)
#define GPU_THREADS 256    // per run
#define GPU_CHUNK 65536    // runs per dispatch

// One threadgroup per run. Each target neuron pulls its incoming synapses in the order Brain::fire() pushes them, so every
// float sum rounds the same way: a hidden neuron that fires resets mid-round, keeping only charge from higher-numbered sources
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
    R"(
#define TARGETS (NEURONS - HIDDEN_START)
#define HIDDEN (EXCLUDING - HIDDEN_START)
struct Slot { uint offsets, outdeg, src, weight; };
struct Run { uint slot, pad; ulong max; };

kernel void run_network(device const uint * arena [[buffer(0)]], device const Slot * slots [[buffer(1)]],
                        device const Run * runs [[buffer(2)]], device const uchar * inputs [[buffer(3)]],
                        device uchar * outputs [[buffer(4)]], device ulong * fires [[buffer(5)]],
                        uint id [[threadgroup_position_in_grid]], uint tid [[thread_position_in_threadgroup]],
                        uint tn [[threads_per_threadgroup]]) {
    threadgroup float pot[TARGETS];
    threadgroup uchar firing[HIDDEN];
    threadgroup uchar in[256];
    threadgroup atomic_uint sum;
    threadgroup ulong total;
    threadgroup bool capped;

    Run run = runs[id];
    Slot slot = slots[run.slot];
    device const uint * off = arena + slot.offsets;
    device const uint * outdeg = arena + slot.outdeg;
    device const ushort * src = (device const ushort *)(arena + slot.src);
    device const float * w = (device const float *)(arena + slot.weight);

    for (uint i = tid; i < 256; i += tn)
        in[i] = inputs[id * 256 + i];
    for (uint n = tid; n < TARGETS; n += tn)
        pot[n] = 0.0f;
    if (tid == 0) {
        atomic_store_explicit(&sum, 0, memory_order_relaxed);
        total = 0;
        capped = false;
    }
    threadgroup_barrier(mem_flags::mem_threadgroup);

    uint local = 0;
    for (uint j = tid; j < INPUTS; j += tn)
        if ((in[j >> 3] >> (7 - (j & 7))) & 1)
            local += outdeg[IN_START + j];
    atomic_fetch_add_explicit(&sum, local, memory_order_relaxed);
    threadgroup_barrier(mem_flags::mem_threadgroup);
    uint input_fires = atomic_load_explicit(&sum, memory_order_relaxed);

    for (uint round = 1; round <= ROUNDS; round++) {
        threadgroup_barrier(mem_flags::mem_threadgroup);
        if (tid == 0)
            atomic_store_explicit(&sum, 0, memory_order_relaxed);
        threadgroup_barrier(mem_flags::mem_threadgroup);

        // leak(): decay, then decide who fires this round
        local = 0;
        for (uint n = tid; n < TARGETS; n += tn) {
            float v = pot[n] * LEAK;
            pot[n] = v;
            if (n < HIDDEN) {
                bool f = v >= THRESHOLD;
                firing[n] = f;
                if (f)
                    local += outdeg[HIDDEN_START + n];
            }
        }
        atomic_fetch_add_explicit(&sum, local, memory_order_relaxed);
        threadgroup_barrier(mem_flags::mem_threadgroup);
        if (tid == 0) {
            uint osc = 0;
            for (uint k = 0; k < OSC; k++)
                if (round % (k + 1) == 0)
                    osc += outdeg[k];
            total += (ulong)input_fires + osc + atomic_load_explicit(&sum, memory_order_relaxed);
            capped = total > run.max;
        }
        threadgroup_barrier(mem_flags::mem_threadgroup);
        if (capped) {
            if (tid == 0)
                fires[id] = ~0ul;
            return;
        }

        // fire(): oscillators, then the inputs' summed charge, then hidden sources in order
        for (uint n = tid; n < TARGETS; n += tn) {
            uint a = off[n], b = off[n + 1];
            float v;
            if (n < HIDDEN && firing[n]) {
                v = THRESHOLD - 1.0f;
                for (uint i = a; i < b; i++)
                    if (src[i] > HIDDEN_START + n && firing[src[i] - HIDDEN_START])
                        v += w[i];
            }
            else {
                v = pot[n];
                uint i = a;
                for (; i < b && src[i] < IN_START; i++)
                    if (round % (src[i] + 1) == 0)
                        v += w[i];
                float charge = 0.0f;
                for (; i < b && src[i] < HIDDEN_START; i++) {
                    uint j = src[i] - IN_START;
                    if ((in[j >> 3] >> (7 - (j & 7))) & 1)
                        charge += w[i];
                }
                v += charge;
                for (; i < b; i++)
                    if (firing[src[i] - HIDDEN_START])
                        v += w[i];
            }
            pot[n] = v;
        }
    }
    threadgroup_barrier(mem_flags::mem_threadgroup);
    for (uint p = tid; p < 256; p += tn) {
        uchar byte = 0;
        for (uint bit = 0; bit < 8; bit++)
            if (pot[EXCLUDING - HIDDEN_START + p * 8 + bit] >= THRESHOLD)
                byte |= 128 >> bit;
        outputs[id * 256 + p] = byte;
    }
    if (tid == 0)
        fires[id] = total;
}
)";

// Network whose batches run on the GPU (Metal), with the same results as Network::run. Single runs stay on the CPU
class NetworkGPU : public Network {
    private:
        struct Slot { uint32_t offsets, outdeg, src, weight; };   // word offsets into the arena
        struct Run { uint32_t slot, pad; uint64_t max; };

        Gpu * gpu = nullptr;
        bool tried = false;
        std::unordered_map<const void *, uint32_t> uploaded;
        std::vector<Slot> slots;
        size_t used = 0;   // arena words

        // Lays a genome out per target neuron, in the order fire() adds to it: by source, genome order within a source
        uint32_t upload(const void * code) {
            auto [it, fresh] = uploaded.try_emplace(code, (uint32_t)slots.size());
            if (!fresh)
                return it->second;
            const std::string & genome = *reinterpret_cast<const std::string *>(code);
            const Synapse * d = reinterpret_cast<const Synapse *>(genome.data());
            const size_t m = genome.size() / sizeof(Synapse), targets = SIZE - HIDDEN_START;
            const size_t words = targets + 1 + EXCLUDING + (m + 1) / 2 + m;
            Slot s = {(uint32_t)used, (uint32_t)(used + targets + 1), (uint32_t)(used + targets + 1 + EXCLUDING),
                      (uint32_t)(used + targets + 1 + EXCLUDING + (m + 1) / 2)};
            uint32_t * arena = (uint32_t *)gpu->buffer(0, (used + words) * 4);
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
            std::vector<uint32_t> cursor(off, off + targets);
            for (uint32_t i : by_source)
                if (fires(d[i])) {
                    uint32_t at = cursor[d[i].output - HIDDEN_START]++;
                    src[at] = d[i].input;
                    w[at] = d[i].multiplier;
                }
            used += words;
            slots.push_back(s);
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
                gpu = Gpu::make(network_kernel, "run_network");
            }
            if (!gpu)   // no Metal device: same runs on the CPU
                return Network::run_batch(runs, n);
            for (size_t first = 0; first < n; first += GPU_CHUNK) {
                size_t k = std::min<size_t>(GPU_CHUNK, n - first);
                std::vector<uint32_t> slot_of(k);
                for (size_t i = 0; i < k; i++)
                    slot_of[i] = upload(runs[first + i].code);
                memcpy(gpu->buffer(1, slots.size() * sizeof(Slot)), slots.data(), slots.size() * sizeof(Slot));
                Run * r = (Run *)gpu->buffer(2, k * sizeof(Run));
                char * in = (char *)gpu->buffer(3, k * 256);
                char * out = (char *)gpu->buffer(4, k * 256);
                uint64_t * f = (uint64_t *)gpu->buffer(5, k * sizeof(uint64_t));
                for (size_t i = 0; i < k; i++) {
                    r[i] = {slot_of[i], 0, runs[first + i].max};
                    memcpy(in + i * 256, runs[first + i].input, 256);
                }
                gpu->run(k, GPU_THREADS);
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
