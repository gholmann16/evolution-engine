#pragma once
#include <cstddef>

// One Metal compute kernel plus the shared buffers bound to it. make() returns nullptr when there's no Metal device
class Gpu {
    public:
        static Gpu * make(const char * source, const char * kernel);
        virtual ~Gpu() {}
        // CPU-visible memory bound at [[buffer(index)]], grown as needed with its contents kept
        virtual void * buffer(int index, size_t bytes) = 0;
        // One dispatch of `groups` threadgroups of `threads` each, waiting for the GPU to finish
        virtual void run(size_t groups, size_t threads) = 0;
};
