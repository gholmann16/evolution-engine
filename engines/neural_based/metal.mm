#import <Metal/Metal.h>
#include "metal.hpp"
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <map>
#include <mutex>
#include <string>
#include <vector>

namespace {
    // Shared by every Gpu: device, compiled kernels and queue are all safe to use from several threads
    id<MTLDevice> device;
    id<MTLCommandQueue> queue;
    std::once_flag opened;
    std::mutex compiling;
    std::map<std::string, id<MTLComputePipelineState>> pipelines;   // by kernel name

    void open_device() {
        device = MTLCreateSystemDefaultDevice();
        if (device)
            queue = [device newCommandQueue];
    }

    id<MTLComputePipelineState> pipeline_for(const char * source, const char * kernel) {
        std::lock_guard<std::mutex> hold(compiling);
        auto found = pipelines.find(kernel);
        if (found != pipelines.end())
            return found->second;
        MTLCompileOptions * options = [MTLCompileOptions new];
        options.mathMode = MTLMathModeSafe;   // IEEE float, so results match the CPU bit for bit
        NSError * error = nil;
        id<MTLComputePipelineState> pipeline = nil;
        id<MTLLibrary> library = [device newLibraryWithSource:@(source) options:options error:&error];
        if (library)
            pipeline = [device newComputePipelineStateWithFunction:[library newFunctionWithName:@(kernel)] error:&error];
        if (!pipeline)
            fprintf(stderr, "metal: %s\n", error.localizedDescription.UTF8String);
        pipelines[kernel] = pipeline;
        return pipeline;
    }

    class MetalGpu : public Gpu {
        private:
            id<MTLComputePipelineState> pipeline;
            NSUInteger threads;
            std::vector<id<MTLBuffer>> buffers;

        public:
            MetalGpu(id<MTLComputePipelineState> pipeline, size_t threads) : pipeline(pipeline), threads(threads) {}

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

            void run(size_t groups) override {
                @autoreleasepool {
                    id<MTLCommandBuffer> commands = [queue commandBuffer];
                    id<MTLComputeCommandEncoder> encoder = [commands computeCommandEncoder];
                    [encoder setComputePipelineState:pipeline];
                    for (size_t i = 0; i < buffers.size(); i++)
                        [encoder setBuffer:buffers[i] offset:0 atIndex:i];
                    [encoder dispatchThreadgroups:MTLSizeMake(groups, 1, 1) threadsPerThreadgroup:MTLSizeMake(threads, 1, 1)];
                    [encoder endEncoding];
                    [commands commit];
                    [commands waitUntilCompleted];
                }
            }
    };
}

Gpu * Gpu::make(const char * source, const char * kernel, size_t threads) {
    std::call_once(opened, open_device);
    if (!device)
        return nullptr;
    id<MTLComputePipelineState> pipeline = pipeline_for(source, kernel);
    return pipeline && pipeline.maxTotalThreadsPerThreadgroup >= threads ? new MetalGpu(pipeline, threads) : nullptr;
}
