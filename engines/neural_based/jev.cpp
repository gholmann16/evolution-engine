#include <jev.hpp>

// Guided, but each elite's adds come from up to 255 options sampled from its odds and weighted by Jev, every elite
// batched into as few requests as fit
class Jev : public Guided {
    private:
        struct Options { std::vector<Synapse> add; std::vector<float> odds; };   // add holds the sign as ±1
        std::unordered_map<const void *, Options> options;

        static std::string label(unsigned short id) {
            if (id < OSCILLATOR_NEURONS)
                return std::format("osc {}", id + 1);
            if (id < HIDDEN_START)
                return std::format("in byte {} bit {}", (id - INPUT_START) / 8, (id - INPUT_START) % 8);
            if (id < EXCLUDING)
                return std::format("hidden {}", id);
            return std::format("out byte {} bit {}", (id - EXCLUDING) / 8, (id - EXCLUDING) % 8);
        }

    protected:
        Synapse guided_add(const void * parent, const Odds & o, float limit) override {
            auto found = options.find(parent);
            if (found == options.end() || found->second.add.empty())
                return Guided::guided_add(parent, o, limit);
            Synapse s = found->second.add[draw(found->second.odds)];
            s.multiplier *= rng_unit() * limit;
            return s;
        }

    public:
        void guide(const Program * elites, size_t count) override {
            Guided::guide(elites, count);
            options.clear();
            std::vector<JevQuestion> questions;
            std::vector<Options *> asked;
            for (size_t e = 0; e < std::min<size_t>(count, GUIDED_ELITES); e++) {
                auto found = odds.find(elites[e].code);
                if (found == odds.end() || found->second.drop.empty())
                    continue;
                const Odds & o = found->second;
                Options & opt = options[elites[e].code];
                for (int tries = 0; tries < 2000 && opt.add.size() < 255; tries++) {
                    unsigned short src = draw(o.source), t = draw(o.target);
                    Synapse s = {.input = src, .output = (unsigned short)(HIDDEN_START + t), .multiplier = o.sign[t] != 0 ? o.sign[t] : (rng() & 1 ? 1.0f : -1.0f)};
                    if (std::none_of(opt.add.begin(), opt.add.end(), [&](const Synapse & a) { return a.input == s.input && a.output == s.output; }))
                        opt.add.push_back(s);
                }
                questions.push_back({std::format("a{}", e), std::format("Network {} scores {}. Which new synapse would most improve its score?", e, elites[e].score), {}});
                for (const Synapse & s : opt.add)
                    questions.back().options.push_back(std::format("{} -> {}, {}", label(s.input), label(s.output), s.multiplier > 0 ? "excitatory" : "inhibitory"));
                asked.push_back(&opt);
            }
            if (questions.empty())
                return;

            std::string test = "current";
            for (int t = 0; t < num_tests; t++)
                if (tests[t] == State::test)
                    test = test_names[t];
            std::string state = std::format(
                "Spiking neural networks are being evolved by mutation to pass the {} test, where a lower score is better, and the "
                "test only reads the first {} output bytes. Neurons: \"in byte B bit K\" and \"out byte B bit K\" are bit K (0 is the "
                "most significant) of input or output byte B, \"osc K\" fires every K rounds, and \"hidden N\" are internal. Each "
                "question's options were sampled from replaying that network: sources by how involved they were, targets by how much "
                "its reward signal wanted them driven harder (excitatory) or softer (inhibitory).", test, State::test->output_bytes());
            std::vector<std::vector<float>> answers = jev_ask(state, questions);
            for (size_t q = 0; q < asked.size(); q++)
                asked[q]->odds = cumulative(answers[q]);   // its floor keeps options Jev rounds to 0 possible
        }
};
