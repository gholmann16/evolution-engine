#include <memory>

// fiber_switch(from, to) saves the callee-saved registers on this stack, stores its top in *from and resumes the stack at
// `to`. A new stack starts in fiber_start, which calls the function and argument fiber_stack() left in its frame
extern "C" void fiber_switch(void ** from, void * to);
extern "C" void fiber_start();
#if defined(__aarch64__)
asm(R"(
.text
.p2align 2
.globl _fiber_switch
_fiber_switch:
    sub sp, sp, #160
    stp x19, x20, [sp, #0]
    stp x21, x22, [sp, #16]
    stp x23, x24, [sp, #32]
    stp x25, x26, [sp, #48]
    stp x27, x28, [sp, #64]
    stp x29, x30, [sp, #80]
    stp d8, d9, [sp, #96]
    stp d10, d11, [sp, #112]
    stp d12, d13, [sp, #128]
    stp d14, d15, [sp, #144]
    mov x9, sp
    str x9, [x0]
    mov sp, x1
    ldp x19, x20, [sp, #0]
    ldp x21, x22, [sp, #16]
    ldp x23, x24, [sp, #32]
    ldp x25, x26, [sp, #48]
    ldp x27, x28, [sp, #64]
    ldp x29, x30, [sp, #80]
    ldp d8, d9, [sp, #96]
    ldp d10, d11, [sp, #112]
    ldp d12, d13, [sp, #128]
    ldp d14, d15, [sp, #144]
    add sp, sp, #160
    ret
.globl _fiber_start
_fiber_start:
    mov x0, x19
    blr x20
    brk #0
)");
#elif defined(__x86_64__)
asm(R"(
.text
.globl _fiber_switch
_fiber_switch:
    pushq %rbp
    pushq %rbx
    pushq %r12
    pushq %r13
    pushq %r14
    pushq %r15
    movq %rsp, (%rdi)
    movq %rsi, %rsp
    popq %r15
    popq %r14
    popq %r13
    popq %r12
    popq %rbx
    popq %rbp
    ret
.globl _fiber_start
_fiber_start:
    movq %rbx, %rdi
    callq *%r12
    ud2
)");
#endif

// The first frame fiber_switch() pops on a new stack: entry(arg) runs once it's switched to, and must never return
inline void * fiber_stack(void * stack, size_t size, void (*entry)(void *), void * arg) {
    uintptr_t top = ((uintptr_t)stack + size) & ~(uintptr_t)15;
#if defined(__aarch64__)
    uint64_t * frame = (uint64_t *)(top - 160);
    memset(frame, 0, 160);
    frame[0] = (uint64_t)arg;            // x19
    frame[1] = (uint64_t)entry;          // x20
    frame[11] = (uint64_t)&fiber_start;  // x30
#else
    uint64_t * frame = (uint64_t *)(top - 56);
    memset(frame, 0, 56);
    frame[3] = (uint64_t)entry;          // r12
    frame[4] = (uint64_t)arg;            // rbx
    frame[6] = (uint64_t)&fiber_start;   // return address
#endif
    return frame;
}

// Scores many children together on the GPU while each one learns exactly as on the CPU. Every child's score() runs in its
// own fiber, which pauses at each run(). Once every fiber has paused, their runs go to the GPU as one batch, so each child
// still sees the same load/run/reward order (and the same caps) its own score() makes
class Lockstep {
    private:
        struct Fiber {
            void * sp;
            void * stack = nullptr;
            bool done = false;
            uint32_t slot, rounds;
            const char * input;
            char * output;
            size_t max, fires;
        };
        struct Run { uint32_t slot, pad; uint64_t max; };
        struct SlotInfo { size_t words, synapses; std::vector<GpuBack> back; };
        struct Answer { uint64_t fires; uint32_t rounds; char output[256]; };   // fires ~0: capped
        static constexpr size_t STACK = 256 * 1024;

        Gpu * gpu;
        void * home;
        std::vector<std::unique_ptr<Fiber>> fibers;
        const Test * test;
        Program * children;
        std::vector<GpuSlot> slots;
        std::vector<SlotInfo> info;
        std::unordered_map<const void *, uint32_t> frozen_slots;
        std::unordered_map<std::string, Answer> answers;   // frozen runs, by slot, max and input
        size_t used = 0;   // arena words

        Lockstep(Gpu * gpu) : gpu(gpu) {}

        static void entry(void * index) {
            Lockstep * ls = active;
            Fiber & f = *ls->fibers[(size_t)index];
            Program & child = ls->children[(size_t)index];
            ls->test->score_into(child);
            f.done = true;
            fiber_switch(&f.sp, ls->home);
        }

        uint32_t * arena() { return (uint32_t *)gpu->buffer(0, used * 4); }

        uint32_t place(const std::string & genome, bool learn, bool keep_back, uint32_t reuse) {
            size_t words = gpu_words(genome.size() / sizeof(Synapse), learn);
            uint32_t id = reuse, at;
            if (reuse < slots.size() && info[reuse].words >= words)
                at = slots[reuse].offsets;
            else {
                id = (uint32_t)slots.size();
                at = (uint32_t)used;
                used += words;
                slots.push_back({});
                info.push_back({words, 0, {}});
            }
            slots[id] = gpu_layout(arena(), at, genome, learn, keep_back ? &info[id].back : nullptr);
            info[id].synapses = arena()[slots[id].offsets + SIZE - HIDDEN_START];
            return id;
        }

        static void deliver(Fiber & fb, uint64_t fires, uint32_t rounds, const char * output) {
            fb.rounds = rounds;
            if (fires == ~0ull)
                fb.fires = fb.max;
            else {
                fb.fires = fires;
                memcpy(fb.output, output, 256);
            }
        }

        // A run that doesn't learn answers the same input the same way every time, so each is only run once per score()
        void dispatch() {
            std::vector<Fiber *> queued;
            std::vector<Answer *> keep;
            std::vector<std::pair<Fiber *, Answer *>> repeats;
            for (size_t i = 0; i < count; i++) {
                Fiber & fb = *fibers[i];
                if (fb.done)
                    continue;
                Answer * a = nullptr;
                if (slots[fb.slot].trace == 0) {
                    std::string key(fb.input, 256);
                    key.append((const char *)&fb.slot, sizeof(fb.slot)).append((const char *)&fb.max, sizeof(fb.max));
                    auto [it, fresh] = answers.try_emplace(std::move(key));
                    if (!fresh) {
                        repeats.push_back({&fb, &it->second});
                        continue;
                    }
                    a = &it->second;
                }
                queued.push_back(&fb);
                keep.push_back(a);
            }
            for (size_t first = 0; first < queued.size(); first += GPU_CHUNK) {
                size_t k = std::min<size_t>(GPU_CHUNK, queued.size() - first);
                memcpy(gpu->buffer(1, slots.size() * sizeof(GpuSlot)), slots.data(), slots.size() * sizeof(GpuSlot));
                Run * r = (Run *)gpu->buffer(2, k * sizeof(Run));
                char * in = (char *)gpu->buffer(3, k * 256);
                char * out = (char *)gpu->buffer(4, k * 256);
                uint64_t * f = (uint64_t *)gpu->buffer(5, k * sizeof(uint64_t));
                uint32_t * rounds = (uint32_t *)gpu->buffer(6, k * sizeof(uint32_t));
                for (size_t i = 0; i < k; i++) {
                    r[i] = {queued[first + i]->slot, 0, queued[first + i]->max};
                    memcpy(in + i * 256, queued[first + i]->input, 256);
                }
                gpu->run(k);
                for (size_t i = 0; i < k; i++) {
                    deliver(*queued[first + i], f[i], rounds[i], out + i * 256);
                    if (Answer * a = keep[first + i]) {
                        a->fires = f[i];
                        a->rounds = rounds[i];
                        memcpy(a->output, out + i * 256, 256);
                    }
                }
            }
            for (auto [fb, a] : repeats)
                deliver(*fb, a->fires, a->rounds, a->output);
        }

    public:
        inline static thread_local Lockstep * active = nullptr;
        int current = -1;     // fiber running now
        size_t count = 0;     // fibers this score()
        uint64_t epoch = 0;   // bumped every score(), so engines know their per-fiber state is stale

        static Lockstep * make() {
            Gpu * gpu = Gpu::make(network_kernel, "run_learning", GPU_THREADS);
            return gpu ? new Lockstep(gpu) : nullptr;
        }

        ~Lockstep() {
            for (auto & f : fibers)
                free(f->stack);
            delete gpu;
        }

        void score(const Test * t, Program * c, size_t n) {
            test = t;
            children = c;
            count = n;
            epoch++;
            slots.clear();
            info.clear();
            frozen_slots.clear();
            answers.clear();
            used = 0;
            while (fibers.size() < n)
                fibers.push_back(std::make_unique<Fiber>());
            for (size_t i = 0; i < n; i++) {
                Fiber & f = *fibers[i];
                if (!f.stack)
                    f.stack = malloc(STACK);
                f.sp = fiber_stack(f.stack, STACK, entry, (void *)i);
                f.done = false;
            }
            active = this;
            size_t left = n;
            while (left) {
                for (size_t i = 0; i < n; i++)
                    if (!fibers[i]->done) {
                        current = (int)i;
                        fiber_switch(&home, fibers[i]->sp);
                        current = -1;
                        left -= fibers[i]->done;
                    }
                if (left)
                    dispatch();
            }
            active = nullptr;
        }

        // Called from the current fiber: waits for the next batch, then gives back fires and how many rounds ran
        size_t run(uint32_t slot, const char * input, char * output, size_t max, uint32_t & rounds) {
            Fiber & f = *fibers[current];
            f.slot = slot;
            f.input = input;
            f.output = output;
            f.max = max;
            fiber_switch(&f.sp, home);
            rounds = f.rounds;
            return f.fires;
        }

        // Hall of famers don't learn, so every fiber shares one copy
        uint32_t frozen(const void * code) {
            auto it = frozen_slots.find(code);
            if (it == frozen_slots.end())
                it = frozen_slots.emplace(code, place(*reinterpret_cast<const std::string *>(code), false, false, ~0u)).first;
            return it->second;
        }

        // A fresh copy that learns, in `reuse`'s space when it fits. keep_back keeps back() for writing it into the genome
        uint32_t learner(const void * code, bool keep_back, uint32_t reuse) {
            return place(*reinterpret_cast<const std::string *>(code), true, keep_back, reuse);
        }

        float * weights(uint32_t slot) { return (float *)(arena() + slots[slot].weight); }
        float * traces(uint32_t slot) { return (float *)(arena() + slots[slot].trace); }
        size_t synapses(uint32_t slot) const { return info[slot].synapses; }
        const std::vector<GpuBack> & back(uint32_t slot) const { return info[slot].back; }
};

// Baldwinian/Lamarckian whose test runs step together on the GPU (see Lockstep). Outside a lockstep score (display, the
// web UI's playground) it's the plain CPU engine. WRITE_BACK is Lamarckian's write-back after every reward(). It only
// depends on the weights at the time, so it waits until something reads the genome (size, equal, load, the end of the score)
template <class Base, bool WRITE_BACK>
class LearningGPU : public Base {
    private:
        struct Loaded {
            uint32_t slot = ~0u, own = ~0u;   // own: this fiber's learning copy, reused by its next load()
            bool learning = false, unwritten = false;
            float baseline = -1;
            int traced_rounds = 0;
            std::string * genome = nullptr;
        };
        Lockstep * lockstep = nullptr;
        bool tried = false;
    public:
        bool learns() const override { return true; }
    private:
        std::vector<Loaded> loads;
        const Lockstep * loads_for = nullptr;
        uint64_t loads_epoch = 0;

        Loaded * fiber() {
            Lockstep * ls = Lockstep::active;
            if (!ls || ls->current < 0)
                return nullptr;
            if (loads_for != ls || loads_epoch != ls->epoch) {
                loads.assign(ls->count, Loaded());
                loads_for = ls;
                loads_epoch = ls->epoch;
            }
            return &loads[ls->current];
        }

        void write_back(Lockstep * ls, Loaded & me) {
            if (!me.unwritten)
                return;
            me.unwritten = false;
            const float * w = ls->weights(me.slot);
            Synapse * data = reinterpret_cast<Synapse *>(me.genome->data());
            size_t at = 0;
            for (const GpuBack & b : ls->back(me.slot))
                if (w[b.at] != 0)
                    data[at++] = {b.input, b.output, w[b.at]};
            me.genome->resize(at * sizeof(Synapse));
        }

        void write_back(const void * code) {
            Loaded * me = fiber();
            if (me && me->genome == code)
                write_back(Lockstep::active, *me);
        }

    public:
        bool score_together(const Test * test, Program * children, size_t n) override {
            if (!tried) {
                tried = true;
                lockstep = Lockstep::make();
            }
            if (!lockstep)   // no Metal device: the test scores them one by one on the CPU
                return false;
            lockstep->score(test, children, n);
            if (loads_for == lockstep)
                for (Loaded & me : loads)
                    write_back(lockstep, me);
            return true;
        }

        void load(const void * code) override {
            Loaded * me = fiber();
            if (!me)
                return Base::load(code);
            write_back(Lockstep::active, *me);
            void ** fame = State::hall_of_fame;
            me->learning = !(fame && std::find(fame, fame + State::total_famers, code) != fame + State::total_famers);
            me->baseline = -1;
            me->traced_rounds = 0;
            me->genome = const_cast<std::string *>(reinterpret_cast<const std::string *>(code));
            me->slot = me->learning ? (me->own = Lockstep::active->learner(code, WRITE_BACK, me->own)) : Lockstep::active->frozen(code);
        }

        size_t run(char input[256], char output[256], size_t max) override {
            Loaded * me = fiber();
            if (!me)
                return Base::run(input, output, max);
            uint32_t rounds;
            size_t fires = Lockstep::active->run(me->slot, input, output, max, rounds);
            if (me->learning)
                me->traced_rounds += rounds;
            return fires;
        }

        void reward(float cost) override {
            Loaded * me = fiber();
            if (!me)
                return Base::reward(cost);
            if (!me->learning)
                return;
            Lockstep * ls = Lockstep::active;
            if (me->traced_rounds > 0) {
                const float step = Base::reward_step(me->baseline, me->traced_rounds, cost);
                float * w = ls->weights(me->slot), * t = ls->traces(me->slot);
                for (size_t i = 0, n = ls->synapses(me->slot); i < n; i++) {
                    w[i] = Base::learned(w[i], step, t[i]);
                    t[i] = 0;
                }
                me->traced_rounds = 0;
            }
            me->unwritten = WRITE_BACK;
        }

        size_t size(const void * code) override {
            write_back(code);
            return Base::size(code);
        }

        bool equal(const void * first, const void * second) override {
            write_back(first);
            write_back(second);
            return Base::equal(first, second);
        }

        ~LearningGPU() { delete lockstep; }
};

using BaldwinianGPU = LearningGPU<Baldwinian, false>;
using LamarckianGPU = LearningGPU<Lamarckian, true>;
