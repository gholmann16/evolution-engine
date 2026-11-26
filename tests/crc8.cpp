#include <string.h>

// Needed for little endian
#define SWAP(x) ((x>>8) & 0xff) | ((x & 0xff)<<8)
#define NUM_TRIES 3

class Crc8 : public Test {
    private:
        // DVB-S2
        // Polynomial x^8 + x^7 + x^6 + x^4 + x^2 + x^0 shifted
        static constexpr unsigned short polynomials[8] = {
            SWAP(0x01D5 << 0), SWAP(0x01D5 << 1), SWAP(0x01D5 << 2), SWAP(0x01D5 << 3),
            SWAP(0x01D5 << 4), SWAP(0x01D5 << 5), SWAP(0x01D5 << 6), SWAP(0x01D5 << 7),
        };

        static char crc8(char input[256]) {
            size_t size = strlen(input);
            for (size_t byte = 0; byte < size; byte++) {
                // Obtain a short pointer for word work
                short * pointer = (short *)(input + byte);
                for (int bit = 7; bit >= 0; bit--) {
                    // If leading bit is 1
                    if (input[byte] >> bit)
                        pointer[0] ^= polynomials[bit];
                }
            }
            // Should already be allocated as originally null byte
            return input[size];
        }

        static void fill_string(char input[256]) {
            for (int i = 0; i < 255; i++) {
                input[i] = rand() % 256;
            }
            input[255] = 0;
        }

        inline static char ** inputs;
        inline static char ** expect;
        inline static size_t current_generation;

        static void prepare_answer() {
            current_generation = State::runs;
            char tmp[256];
            for (int i = 0; i < NUM_TRIES; i++) {
                free(inputs[i]);
                free(expect[i]);
                inputs[i] = (char *)malloc(256);
                fill_string(inputs[i]);
                expect[i] = (char *)malloc(2);

                memcpy(tmp, inputs[i], 256);
                expect[i][0] = crc8(tmp);
                expect[i][1] = 0;
            }
        }

    public:
        Crc8() {
            inputs = (char **)calloc(NUM_TRIES, sizeof(char *));
            expect = (char **)calloc(NUM_TRIES, sizeof(char *));
            current_generation = -1;
        }

        int output_bytes() const override { return 1; }

        // Its checksums of 3 fixed inputs, the same every generation
        uint64_t fingerprint(const void * code) const override {
            Hashing h(State::engine, 1);
            FixedBytes bytes(3);
            h.load(code);
            for (int t = 0; t < 3; t++) {
                alignas(256) char input[256], output[256] = {0};
                for (int i = 0; i < 255; i++)
                    input[i] = bytes.next();
                input[255] = 0;
                h.run(input, output, State::max_runtime);
            }
            return h.hash;
        }

        // The champion's checksum for each of this generation's inputs
        Showcase showcase(const void * first, const void * second) const override {
            Showcase show;
            if (current_generation == (size_t)-1 || !inputs[0])
                return show;
            show.title = "Champion on this generation's CRC-8 inputs";
            State::engine->load(first);
            int correct = 0;
            for (int i = 0; i < NUM_TRIES; i++) {
                alignas(256) char output[256] = {0};
                alignas(256) char input[256];
                memcpy(input, inputs[i], 256);
                bool capped = State::engine->run(input, output, State::max_runtime) == State::max_runtime;
                char line[160];
                int at = snprintf(line, sizeof line, "trial %d: %3zu bytes, starting", i + 1, strlen(inputs[i]));
                for (int k = 0; k < 6 && inputs[i][k]; k++)
                    at += snprintf(line + at, sizeof line - at, " %02x", (unsigned char)inputs[i][k]);
                if (capped)
                    snprintf(line + at, sizeof line - at, "...  expected %02x, hit the runtime cap\n", (unsigned char)expect[i][0]);
                else
                    snprintf(line + at, sizeof line - at, "...  expected %02x, got %02x  %s\n", (unsigned char)expect[i][0], (unsigned char)output[0], output[0] == expect[i][0] ? "right" : "wrong");
                correct += !capped && output[0] == expect[i][0];
                show.text += line;
            }
            show.text += std::to_string(correct) + "/" + std::to_string(NUM_TRIES) + " right";
            return show;
        }

        void score_batch(Program * children, size_t n) const override {
            if (!State::engine->batches())
                return Test::score_batch(children, n);
            if (current_generation != State::runs)
                prepare_answer();
            State::engine->batch_begin();
            std::vector<BatchRun> runs(n * NUM_TRIES);
            std::vector<char> out(n * NUM_TRIES * 256, 0);
            for (size_t r = 0; r < runs.size(); r++)
                runs[r] = {children[r / NUM_TRIES].code, inputs[r % NUM_TRIES], &out[r * 256], State::max_runtime, 0};
            State::engine->run_batch(runs.data(), runs.size());
            for (size_t c = 0; c < n; c++) {
                size_t runtime = 0;
                bool failed = false;
                for (int t = 0; t < NUM_TRIES && !failed; t++) {
                    runtime += runs[c * NUM_TRIES + t].fires;
                    failed = runtime >= State::max_runtime || expect[t][0] != out[(c * NUM_TRIES + t) * 256];
                }
                children[c].score = failed ? State::max_runtime * 50 : runtime + State::engine->size(children[c].code) * 5;
            }
        }

        size_t score(const void * code) const override {
            if (current_generation != State::runs)
                prepare_answer();

            State::engine->load(code);

            int times = 0;
            size_t runtime = 0;
            while (times < NUM_TRIES) {
                alignas(256) char output[256] = {0};
                alignas(256) char input[256];
                memcpy(input, inputs[times], 256);

                runtime += State::engine->run(input, output, State::max_runtime - runtime);
                if (runtime == State::max_runtime || expect[times][0] != output[0])
                    return State::max_runtime * 50;

                times++;
            }

            return runtime + State::engine->size(code) * 5;
        }

        std::string display(const void * code) const override {
            if (current_generation != State::runs)
                prepare_answer();

            State::engine->load(code);
            int correct = 0;
            for (int i = 0; i < NUM_TRIES; i++) {
                alignas(256) char output[256] = {0};
                alignas(256) char input[256];
                memcpy(input, inputs[i], 256);
                State::engine->run(input, output, State::max_runtime);
                if (output[0] == expect[i][0])
                    correct++;
            }
            return std::to_string(correct) + "/" + std::to_string(NUM_TRIES) + " correct";
        }

        ~Crc8() {
            free(inputs);
            free(expect);
        }
};
