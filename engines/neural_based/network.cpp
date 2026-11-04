#include "brain.hpp"
#include <numeric>
#include <functional>

class Network : public Brain {
    public:
        // A network answers the same input the same way every time, so tests can batch it and run each (genome, board) once
        bool batches() const override { return true; }

        void run_batch(BatchRun * runs, size_t n) override {
            std::vector<size_t> order(n);
            std::iota(order.begin(), order.end(), 0);
            std::stable_sort(order.begin(), order.end(), [&](size_t a, size_t b) { return std::less<const void *>()(runs[a].code, runs[b].code); });
            const void * loaded = nullptr;
            for (size_t i : order) {
                if (runs[i].code != loaded)
                    load(loaded = runs[i].code);
                alignas(256) char input[256];
                memcpy(input, runs[i].input, 256);
                runs[i].fires = run(input, runs[i].output, runs[i].max);
            }
        }
};
