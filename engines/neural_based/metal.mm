#import <Metal/Metal.h>
#include "metal.hpp"
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <vector>

namespace {
    // Shared by every Gpu: device, compiled kernel and queue are all safe to use from several threads
    id<MTLDevice> device;
    id<MTLComputePipelineState> pipeline;
    id<MTLCommandQueue> queue;
    std::once_flag compiled;

    void compile(const char * source, const char * kernel) {
        device = MTLCreateSystemDefaultDevice();
        if (!device)
            return;
        MTLCompileOptions * options = [MTLCompileOptions new];
        options.mathMode = MTLMathModeSafe;   // IEEE float, so results match the CPU bit for bit
        NSError * error = nil;
        id<MTLLibrary> library = [device newLibraryWithSource:@(source) options:options error:&error];
        if (library)
            pipeline = [device newComputePipelineStateWithFunction:[library newFunctionWithName:@(kernel)] error:&error];
        if (!pipeline) {
            fprintf(stderr, "metal: %s\n", error.localizedDescription.UTF8String);
            return;
        }
        queue = [device newCommandQueue];
    }

    class MetalGpu : public Gpu {
        private:
            std::vector<id<MTLBuffer>> buffers;

        public:
            void * buffer(int index, size_t bytes) override {
                if ((int)buffers.size() <= index)
                    buffers.resize(index + 1, nil);
                __strong id<MTLBuffer> & b = buffers[index];
                if (!b || b.length < bytes) {
                    id<MTLBuffer> grown = [device newBufferWithLength:std::max<size_t>(bytes, b ? b.length * 2 : 4096) options:MTLResourceStorageModeShared];
                    if (b)
                        memcpy(grown.contents, b.contents, b.length);
                    b = grown;
                }
                return b.contents;
            }

            void run(size_t groups, size_t threads) override {
                @autoreleasepool {
                    id<MTLCommandBuffer> commands = [queue commandBuffer];
                    id<MTLComputeCommandEncoder> encoder = [commands computeCommandEncoder];
                    [encoder setComputePipelineState:pipeline];
                    for (size_t i = 0; i < buffers.size(); i++)
                        [encoder setBuffer:buffers[i] offset:0 atIndex:i];
                    NSUInteger width = std::min<NSUInteger>(threads, pipeline.maxTotalThreadsPerThreadgroup);
                    [encoder dispatchThreadgroups:MTLSizeMake(groups, 1, 1) threadsPerThreadgroup:MTLSizeMake(width, 1, 1)];
                    [encoder endEncoding];
                    [commands commit];
                    [commands waitUntilCompleted];
                }
            }
    };
}

Gpu * Gpu::make(const char * source, const char * kernel) {
    std::call_once(compiled, compile, source, kernel);
    return pipeline ? new MetalGpu() : nullptr;
}
