#pragma once
#include <state.hpp>
#include <cstdint>
#include <string>

// Runs another engine and hashes every output it gives (the bytes the test reads, and whether the run hit the cap), for
// Test::fingerprint(). Everything else passes straight through
class Hashing : public Engine {
    public:
        Engine * inner;
        int bytes;
        uint64_t hash = 0xcbf29ce484222325ull;   // FNV-1a

        Hashing(Engine * e, int output_bytes) : inner(e), bytes(output_bytes) {}

        void mix(unsigned char byte) { hash = (hash ^ byte) * 0x100000001b3ull; }

        size_t run(char input[256], char output[256], size_t max) override {
            size_t fires = inner->run(input, output, max);
            mix(fires >= max);
            for (int i = 0; i < bytes; i++)
                mix(output[i]);
            return fires;
        }
        void load(const void * code) override { inner->load(code); }
        void reward(float cost) override { inner->reward(cost); }
        bool learns() const override { return inner->learns(); }
        void * ancestor_prog() override { return inner->ancestor_prog(); }
        void evolve(const void * parent, void * child, size_t randomness) override { inner->evolve(parent, child, randomness); }
        std::string debug(const void * code) override { return inner->debug(code); }
        std::string compile(const void * code) override { return inner->compile(code); }
        bool equal(const void * a, const void * b) override { return inner->equal(a, b); }
        size_t size(const void * code) override { return inner->size(code); }
        void copy_into(const void * parent, void * child) override { inner->copy_into(parent, child); }
};

// A fixed stream of bytes, the same in every run and generation, for fingerprints over fixed inputs
struct FixedBytes {
    uint64_t x;
    explicit FixedBytes(uint64_t seed) : x(seed) {}
    unsigned char next() {
        uint64_t z = (x += 0x9E3779B97F4A7C15ull);
        z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
        z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
        return (unsigned char)(z ^ (z >> 31));
    }
};
