#include <unordered_map>

#define GUIDED_ELITES 100    // most elites replayed per generation
#define GUIDED_SHARE 0.25f   // share of each child's adds and deletes drawn from the replay's odds instead of chance
#define GUIDED_FLOOR 0.1f    // share of each draw spread evenly, so every neuron and synapse stays possible

// Network whose mutation leans on a frozen replay of each elite. Every neuron gets odds of starting a connection (how
// involved it was), every neuron odds of receiving one (how much the run wanted it driven harder or softer, which sets
// the sign), and every synapse odds of being deleted (rarely firing, or pushed weaker by the reward signal)
class Guided : public Network {
    protected:
        struct Odds {
            std::vector<float> source;   // cumulative, over neurons 0..EXCLUDING
            std::vector<float> target;   // cumulative, over neurons HIDDEN_START..SIZE
            std::vector<float> sign;     // per target: +1 wanted harder, -1 softer, 0 no preference
            std::vector<float> drop;     // per synapse in the elite's genome order, relative to the average
        };
        std::unordered_map<const void *, Odds> odds;   // per elite, rebuilt every generation

        // (1 - GUIDED_FLOOR) by weight, the rest spread evenly
        static std::vector<float> cumulative(const std::vector<float> & weights) {
            double total = 0, sum = 0;
            for (float w : weights)
                total += w;
            std::vector<float> c(weights.size());
            for (size_t i = 0; i < weights.size(); i++) {
                sum += total > 0 ? (1 - GUIDED_FLOOR) * weights[i] / total + GUIDED_FLOOR / weights.size() : 1.0 / weights.size();
                c[i] = sum;
            }
            return c;
        }

        size_t draw(const std::vector<float> & c) {
            return std::upper_bound(c.begin(), c.end(), rng_unit() * c.back()) - c.begin();
        }

        // One new synapse from the parent's odds; Jev overrides it
        virtual Synapse guided_add(const void * parent, const Odds & o, float limit) {
            unsigned short src = draw(o.source), t = draw(o.target);
            float sign = o.sign[t] != 0 ? o.sign[t] : (rng() & 1 ? 1.0f : -1.0f);
            return Synapse{.input = src, .output = (unsigned short)(HIDDEN_START + t), .multiplier = sign * rng_unit() * limit};
        }

    private:
        // Replays one elite with frozen weights, recording what reward() would push and how often each neuron fires
        void suggest(const void * elite, Odds & o) {
            recording = true;
            credit.clear();
            fired.assign(SIZE, 0);
            State::test->score(elite);
            recording = false;

            const int n = head[SIZE];
            if ((int)credit.size() != n || n == 0)
                return;

            // Only synapses that can reach an output byte the test reads count toward involvement and demand
            const Synapse * data = reinterpret_cast<const Synapse *>(reinterpret_cast<const std::string *>(elite)->data());
            std::vector<bool> kept = reachable_from_outputs(data, n, State::test->output_bytes());

            std::vector<float> involvement(EXCLUDING, 0), demand(SIZE - HIDDEN_START, 0);
            float worst = 0;
            for (int i = 0; i < EXCLUDING; i++)
                for (int s = head[i]; s < tail[i]; s++) {
                    worst = std::min(worst, credit[s]);
                    unsigned short out = synapses[s].output;
                    if (!kept[out])
                        continue;
                    involvement[i] += std::fabs(credit[s]);
                    demand[out - HIDDEN_START] += (synapses[s].weight > 0 ? 1 : -1) * credit[s];
                }
            o.sign.resize(demand.size());
            for (size_t t = 0; t < demand.size(); t++) {
                o.sign[t] = demand[t] > 0 ? 1.0f : demand[t] < 0 ? -1.0f : 0.0f;
                demand[t] = std::fabs(demand[t]);
            }
            o.source = cumulative(involvement);
            o.target = cumulative(demand);

            // load() keeps genome order within each source row, so a cursor per row maps genome order to credit
            std::vector<int> cursor(head, head + SIZE);
            o.drop.resize(n);
            double total = 0;
            for (int i = 0; i < n; i++) {
                int s = cursor[data[i].input]++;
                o.drop[i] = 1.0f / (1 + fired[data[i].input]) + (worst < 0 ? std::max(0.0f, credit[s] / worst) : 0.0f);
                total += o.drop[i];
            }
            for (float & d : o.drop)
                d *= n / total;   // averages 1, so the share of deletes stays the share
        }

    public:
        void guide(const Program * elites, size_t count) override {
            odds.clear();
            for (size_t e = 0; e < std::min<size_t>(count, GUIDED_ELITES); e++)
                suggest(elites[e].code, odds[elites[e].code]);
        }

        // Brain::evolve's mutation, except GUIDED_SHARE of the adds come from guided_add() and the same share of deletes
        // moves from random positions to the parent's drop odds
        void evolve(const void * parent, void * child, size_t randomness) override {
            auto found = odds.find(parent);
            if (found == odds.end() || found->second.drop.empty()) {
                Network::evolve(parent, child, randomness);
                return;
            }
            const Odds & o = found->second;
            rng_reseed_from_rand();

            const std::string & parent_ref = *reinterpret_cast<const std::string *>(parent);
            std::string & child_ref = *reinterpret_cast<std::string *>(child);
            const Synapse * data = reinterpret_cast<const Synapse *>(parent_ref.data());
            size_t count = parent_ref.size() / sizeof(Synapse);
            child_ref.clear();
            child_ref.reserve(parent_ref.size() + parent_ref.size() / 8);

            float diff = randomness / 1000.0f;
            int changes = std::min<int>(rng_below((uint32_t)std::pow(count, 0.9 - diff) + 1), (int)count - 1);
            float guided_delete = GUIDED_SHARE * changes / count;
            for (size_t i = 0; i < count; i++) {
                if (rng_unit() < guided_delete * o.drop[i])
                    continue;
                int chance = (int)rng_below((uint32_t)count);
                Synapse addition;
                if (chance < changes) { // add
                    float limit = chance % 4 + 1;
                    if (rng_unit() < GUIDED_SHARE)
                        addition = guided_add(parent, o, limit);
                    else if (rng() & 1)
                        addition = Synapse{.input = data[rng_below((uint32_t)count)].input,
                                           .output = static_cast<unsigned short>(HIDDEN_START + rng_below(SIZE - HIDDEN_START)),
                                           .multiplier = -limit + rng_unit() * (2 * limit)};
                    else
                        addition = Synapse{.input = static_cast<unsigned short>(rng_below(EXCLUDING)),
                                           .output = data[rng_below((uint32_t)count)].output,
                                           .multiplier = -limit + rng_unit() * (2 * limit)};
                    i--; // i-- to run again
                }
                else if (chance < changes * 2) { // delete, unless this one moved to the drop odds above
                    if (rng_unit() >= GUIDED_SHARE)
                        continue;
                    addition = data[i];
                }
                else // modify
                    addition = data[i];

                switch(rng_below((uint32_t)randomness)) {
                    case 0: case 4: addition.multiplier *= 0.975f + rng_unit() * 0.05f; break;
                    case 1: case 5: addition.multiplier *= 0.925f + rng_unit() * 0.15f; break;
                    case 2: case 6: addition.multiplier *= 0.875f + rng_unit() * 0.25f; break;
                    case 3: case 7: addition.multiplier *= 0.825f + rng_unit() * 0.35f; break;
                }
                child_ref.append(reinterpret_cast<const char*>(&addition), sizeof(Synapse));
            }
        }
};
