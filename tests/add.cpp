struct alignas(256) AlignedBuffer {
    char data[256];
};

class Add : public Test {
    private:
        inline static AlignedBuffer inputs[10];
        inline static unsigned char sum[10];
        inline static size_t current_generation = -1;

        static void prepare_answer() {
            current_generation = State::runs;
            for (int i = 0; i < 10; i++) {
                inputs[i].data[0] = rand() % 256;
                inputs[i].data[1] = rand() % 256;
                sum[i] = (unsigned char)(inputs[i].data[0] + (unsigned char)inputs[i].data[1]);
            }
        }

    public:
        int output_bytes() const override { return 1; }

        // Its sums of 16 fixed pairs, the same every generation
        uint64_t fingerprint(const void * code) const override {
            Hashing h(State::engine, 1);
            FixedBytes bytes(1);
            h.load(code);
            for (int i = 0; i < 16; i++) {
                alignas(256) char input[256] = {0}, output[256] = {0};
                input[0] = bytes.next();
                input[1] = bytes.next();
                h.run(input, output, State::max_runtime);
            }
            return h.hash;
        }

        // The champion's answer to each of the sums this generation was scored on
        Showcase showcase(const void * first, const void * second) const override {
            Showcase show;
            if (current_generation == (size_t)-1)
                return show;
            show.title = "Champion on this generation's sums";
            State::engine->load(first);
            int correct = 0;
            for (int i = 0; i < 10; i++) {
                alignas(256) char output[256] = {0};
                bool capped = State::engine->run(inputs[i].data, output, State::max_runtime) == State::max_runtime;
                unsigned a = (unsigned char)inputs[i].data[0], b = (unsigned char)inputs[i].data[1], got = (unsigned char)output[0];
                char line[96];
                if (capped)
                    snprintf(line, sizeof line, "%3u + %3u = %3u   hit the runtime cap\n", a, b, sum[i]);
                else
                    snprintf(line, sizeof line, "%3u + %3u = %3u   got %3u  %s\n", a, b, sum[i], got, got == sum[i] ? "right" : "wrong");
                correct += !capped && got == sum[i];
                show.text += line;
            }
            show.text += std::to_string(correct) + "/10 right (sums wrap at 256)";
            return show;
        }

        void score_batch(Program * children, size_t n) const override {
            if (!State::engine->batches())
                return Test::score_batch(children, n);
            if (current_generation != State::runs)
                prepare_answer();
            State::engine->batch_begin();
            std::vector<BatchRun> runs(n * 10);
            std::vector<char> out(n * 10 * 256, 0);
            for (size_t r = 0; r < runs.size(); r++)
                runs[r] = {children[r / 10].code, inputs[r % 10].data, &out[r * 256], State::max_runtime, 0};
            State::engine->run_batch(runs.data(), runs.size());
            for (size_t c = 0; c < n; c++) {
                size_t runtime = 0, error = 0;
                bool capped = false;
                for (int i = 0; i < 10 && !capped; i++) {
                    runtime += runs[c * 10 + i].fires;
                    capped = runtime >= State::max_runtime;
                    error += abs(sum[i] - (unsigned char)out[(c * 10 + i) * 256]);
                }
                children[c].score = capped ? State::max_runtime * 50 : error ? runtime + State::engine->size(children[c].code) * 5 + error * 10000 : 0;
            }
        }

        size_t score(const void * code) const override {
            if (current_generation != State::runs)
            prepare_answer();

            State::engine->load(code);

            size_t runtime = 0;
            size_t error = 0;

            for (int i = 0; i < 10; i++) {
                alignas(256) char output[256] = {0};

                runtime += State::engine->run(inputs[i].data, output, State::max_runtime - runtime);
                if (runtime == State::max_runtime)
                    return State::max_runtime * 50;

                int trial_error = abs(sum[i] - (unsigned char)output[0]);
                State::engine->reward(trial_error);
                error += trial_error;
            }

            return error ? runtime + State::engine->size(code) * 5 + error * 10000 : 0;
        }

        std::string display(const void * code) const override {
            if (current_generation != State::runs)
                prepare_answer();

            State::engine->load(code);
            int correct = 0;
            for (int i = 0; i < 10; i++) {
                alignas(256) char output[256] = {0};
                State::engine->run(inputs[i].data, output, State::max_runtime);
                if ((unsigned char)output[0] == sum[i])
                    correct++;
            }
            return std::to_string(correct) + "/10 correct";
        }
};
