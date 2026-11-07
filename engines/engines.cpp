#include <state.hpp>
#include "neural_based/network.cpp"
#include "neural_based/baldwinian.cpp"
#include "neural_based/lamarckian.cpp"
#include "neural_based/guided.cpp"
#include "neural_based/jev.cpp"
#ifdef __APPLE__   // Metal
#include "neural_based/network_gpu.cpp"
#include "neural_based/learning_gpu.cpp"
#endif
#include "brainfuck_based/brainfuck.cpp"
#ifdef __x86_64__   // JitFuck and Skipfuck emit x86-64 machine code
#include "brainfuck_based/assembler.cpp"
#include "brainfuck_based/skipfuck.cpp"
#endif

const char * engine_names[] {
    "Network",
    "Brainfuck",
    "Baldwinian",
    "Lamarckian",
    "Guided",
    "Jev",
#ifdef __APPLE__
    "NetworkGPU",
    "BaldwinianGPU",
    "LamarckianGPU",
#endif
#ifdef __x86_64__
    "JitFuck",
    "Skipfuck",
#endif
};

// One constructor per engine, in the same order as engine_names[] -- the
// only place that needs to know every concrete engine type. No standing
// instances: make_engine()/clone_engine() build exactly what's asked for.
static Engine * (*raw_factories[])() {
    [] () -> Engine * { return new Network(); },
    [] () -> Engine * { return new Brainfuck(); },
    [] () -> Engine * { return new Baldwinian(); },
    [] () -> Engine * { return new Lamarckian(); },
    [] () -> Engine * { return new Guided(); },
    [] () -> Engine * { return new Jev(); },
#ifdef __APPLE__
    [] () -> Engine * { return new NetworkGPU(); },
    [] () -> Engine * { return new BaldwinianGPU(); },
    [] () -> Engine * { return new LamarckianGPU(); },
#endif
#ifdef __x86_64__
    [] () -> Engine * { return new JitFuck(); },
    [] () -> Engine * { return new Skipfuck(); },
#endif
};

int num_engines = sizeof(raw_factories) / sizeof(raw_factories[0]);

Engine * make_engine(int id) {
    Engine * e = raw_factories[id]();
    e->factory_id = id;
    return e;
}

Engine * clone_engine(const Engine * e) {
    return make_engine(e->factory_id);
}
