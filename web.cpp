// Browser front end: ./web.out [port] [-w workers], then open http://localhost:8080. Evolution runs on its own thread and
// publishes a snapshot after every generation; a small HTTP loop serves web/index.html and the JSON the page polls
#include <state.hpp>
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
#include <signal.h>
#include <algorithm>
#include <atomic>
#include <cctype>
#include <ctime>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

bool cli_interpret();   // runner.cpp: hall of fame, repeat count, stop when solved or stuck
void populate(const void * ancestor);

namespace {
    struct Top { std::string code; size_t score, size; GameRecord games; };

    std::mutex lock;   // guards everything below until the next blank line
    std::string message = "idle";
    std::vector<std::vector<size_t>> history;   // generation, then the population's score at percentiles 100..0
    std::vector<Top> top;
    std::vector<State::Famer> hall;   // the hall of fame, newest first
    std::string champion_display;
    Showcase showcase_now;         // the latest generation's Test::showcase()
    size_t showcase_generation = 0;
    int engine_id = -1, test_id = -1;
    double seconds = 0;

    std::thread worker;
    std::atomic<bool> running{false};
    std::filesystem::path ancestor_dir = "ancestors";   // genome files to start from, offered to the engines that can parse them
    const int percentiles[] = {100, 99, 98, 97, 96, 95, 94, 93, 92, 91, 90, 80, 70, 60, 50, 40, 30, 20, 10, 9, 8, 7, 6, 5, 4, 3, 2, 1, 0};

    void publish(double took) {
        std::vector<size_t> row = {State::runs};
        for (int p : percentiles)
            row.push_back(State::children[p * (State::total_creatures - 1) / 100].score);
        std::vector<Top> best;
        for (size_t i = 0; i < std::min<size_t>(10, State::total_creatures); i++)
            best.push_back({*static_cast<std::string *>(State::children[i].code), State::children[i].score, State::engine->size(State::children[i].code), State::children[i].games});
        // Copies, so learning engines can't write back into the real genomes. The runner-up is the best genome that
        // isn't the champion again, so a showcase game isn't a mirror match whenever one can be avoided
        size_t runner_up = State::total_creatures > 1 ? 1 : 0;
        for (size_t i = 1; i < std::min<size_t>(State::total_creatures, 100); i++)
            if (!State::engine->equal(State::children[0].code, State::children[i].code)) {
                runner_up = i;
                break;
            }
        std::string copy = best[0].code, second = *static_cast<std::string *>(State::children[runner_up].code);
        Showcase show = State::test->showcase(&copy, &second);   // before display(): it may move on to the next generation's trials
        copy = best[0].code;
        std::string shown = State::test->display(&copy);
        std::lock_guard<std::mutex> hold(lock);
        if (State::runs)
            history.push_back(row);
        top = std::move(best);
        hall = State::hall_info;
        champion_display = shown;
        showcase_now = std::move(show);
        showcase_generation = State::runs;
        seconds = took;
    }

    // ancestor: a genome from Engine::parse() to start every child and hall of famer from, or nullptr for the engine's own
    void evolve(int engine, int evolver, int test, std::string * ancestor) {
        State::engine = make_engine(engine);
        State::comp = make_engine(engine);
        State::evolver = evolvers[evolver];
        State::test = tests[test];
        State::runs = 0;
        State::repetitions = 0;

        srand(1);   // same ancestors as a fresh CLI run, so a seed plays out the same in both
        State::children = new Program[State::total_creatures]();
        State::hall_of_fame = new void * [State::total_famers];
        populate(ancestor);
        delete ancestor;
        parallel_score(0, State::total_creatures);
        publish(0);

        std::string end = "stopped";
        while (running && State::runs < State::max_executions) {
            auto start = std::chrono::steady_clock::now();
            srand(State::seed + State::runs);
            State::evolver->evolve();
            State::evolver->score_all();
            State::evolver->sort();
            State::runs++;
            bool go = cli_interpret();
            publish(std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count());
            if (!go) {
                end = State::children[0].score == 0 ? "solved" : "gave up: champion stopped changing";
                break;
            }
        }
        if (State::runs >= State::max_executions)
            end = "finished";
        for (size_t i = 0; i < State::total_creatures; i++)
            delete static_cast<std::string *>(State::children[i].code);
        for (size_t f = 0; f < State::total_famers; f++)
            delete static_cast<std::string *>(State::hall_of_fame[f]);
        delete[] State::children;
        delete[] State::hall_of_fame;
        delete State::engine;
        delete State::comp;
        running = false;
        std::lock_guard<std::mutex> hold(lock);
        message = end;
    }

    void stop() {
        running = false;
        if (worker.joinable())
            worker.join();
    }

    // HTTP side

    std::string param(const std::string & query, const std::string & name, const std::string & fallback = "") {
        std::string key = name + "=";
        for (size_t at = 0; at < query.size();) {
            size_t end = query.find('&', at);
            if (end == std::string::npos)
                end = query.size();
            if (query.compare(at, key.size(), key) == 0)
                return query.substr(at + key.size(), end - at - key.size());
            at = end + 1;
        }
        return fallback;
    }

    std::string decode(const std::string & s) {
        std::string out;
        for (size_t i = 0; i < s.size(); i++) {
            if (s[i] == '+')
                out += ' ';
            else if (s[i] == '%' && i + 2 < s.size())
                out += (char)strtol(s.substr(i + 1, 2).c_str(), nullptr, 16), i += 2;
            else
                out += s[i];
        }
        return out;
    }

    std::string read_file(const std::filesystem::path & path) {
        std::ifstream file(path);
        std::stringstream text;
        text << file.rdbuf();
        return text.str();
    }

    // Names of the files in ancestor_dir that engine `id` reads as one of its genomes
    std::vector<std::string> ancestors_for(int id) {
        std::vector<std::string> names;
        std::error_code missing;
        Engine * e = make_engine(id);
        for (const auto & entry : std::filesystem::directory_iterator(ancestor_dir, missing))
            if (entry.is_regular_file())
                if (void * code = e->parse(read_file(entry.path()))) {
                    names.push_back(entry.path().filename().string());
                    delete static_cast<std::string *>(code);
                }
        delete e;
        std::sort(names.begin(), names.end());
        return names;
    }

    size_t number(const std::string & query, const std::string & name, size_t fallback) {
        std::string v = param(query, name);
        return v.empty() ? fallback : strtoull(v.c_str(), nullptr, 10);
    }

    std::string quote(const std::string & s) {
        std::string out = "\"";
        for (unsigned char c : s) {
            if (c == '"' || c == '\\')
                out += '\\', out += c;
            else if (c == '\n')
                out += "\\n";
            else if (c < 0x20 || c >= 0x7f) {
                char hex[8];
                snprintf(hex, sizeof hex, "\\u%04x", c);
                out += hex;
            }
            else
                out += c;
        }
        return out + "\"";
    }

    template <typename List>
    std::string names(List list, int n) {
        std::string out = "[";
        for (int i = 0; i < n; i++)
            out += (i ? "," : "") + quote(list[i]);
        return out + "]";
    }

    // Runs one of the published top genomes on this thread's own engine
    size_t run_top(size_t i, char input[256], char output[256]) {
        static Engine * engine = nullptr;
        static int engine_for = -1;
        std::string code;
        int id;
        {
            std::lock_guard<std::mutex> hold(lock);
            if (i >= top.size())
                return SIZE_MAX;
            code = top[i].code;
            id = engine_id;
        }
        if (engine_for != id) {
            delete engine;
            engine = make_engine(id);
            engine_for = id;
        }
        engine->load(&code);
        return engine->run(input, output, State::max_runtime);
    }

    // body: what a POST sent, an uploaded ancestor genome's text for /api/start
    std::string api(const std::string & path, const std::string & query, const std::string & body) {
        if (path == "/api/options") {
            return "{\"engines\":" + names(engine_names, num_engines) + ",\"evolvers\":" + names(evolver_names, num_evolvers) +
                   ",\"tests\":" + names(test_names, num_tests) + ",\"children\":" + std::to_string(State::total_creatures) +
                   ",\"famers\":" + std::to_string(State::total_famers) + ",\"randomness\":" + std::to_string(State::def_rand) +
                   ",\"runtime\":" + std::to_string(State::max_runtime) + "}";
        }
        if (path == "/api/start") {
            stop();
            int engine = number(query, "engine", 0), evolver = number(query, "evolver", 0), test = number(query, "test", 0);
            if (engine >= num_engines || evolver >= num_evolvers || test >= num_tests)
                return "{\"error\":\"unknown engine, evolver or test\"}";
            std::string * ancestor = nullptr, name = decode(param(query, "ancestor")), text = body;
            if (text.empty() && !name.empty()) {
                if (name.find('/') != std::string::npos || name[0] == '.')
                    return "{\"error\":\"bad ancestor name\"}";
                text = read_file(ancestor_dir / name);
            }
            if (!text.empty() || !name.empty()) {
                Engine * e = make_engine(engine);
                ancestor = static_cast<std::string *>(e->parse(text));
                delete e;
                if (!ancestor)
                    return "{\"error\":" + quote((name.empty() ? std::string("that file") : name) + " isn't a " + engine_names[engine] + " genome") + "}";
            }
            State::total_creatures = std::max<size_t>(2, number(query, "children", State::total_creatures));
            State::total_famers = number(query, "famers", State::total_famers);
            State::def_rand = std::max<size_t>(1, number(query, "randomness", State::def_rand));
            State::max_runtime = std::max<size_t>(1, number(query, "runtime", State::max_runtime));
            State::max_executions = number(query, "generations", 0) ? number(query, "generations", 0) : (size_t)-1;
            State::seed = number(query, "seed", 0) ? number(query, "seed", 0) : (size_t)time(nullptr);
            State::behavior_hall = number(query, "behavior", 0) != 0;
            {
                std::lock_guard<std::mutex> hold(lock);
                history.clear();
                top.clear();
                hall.clear();
                champion_display.clear();
                showcase_now = Showcase();
                showcase_generation = 0;
                engine_id = engine;
                test_id = test;
                message = "running";
            }
            running = true;
            worker = std::thread(evolve, engine, evolver, test, ancestor);
            return "{\"seed\":" + std::to_string(State::seed) + "}";
        }
        if (path == "/api/ancestors") {
            int engine = number(query, "engine", 0);
            std::vector<std::string> list = engine < num_engines ? ancestors_for(engine) : std::vector<std::string>();
            return "{\"ancestors\":" + names(list, (int)list.size()) + "}";
        }
        if (path == "/api/stop") {
            stop();
            return "{}";
        }
        if (path == "/api/state") {
            size_t since = number(query, "since", 0);
            std::lock_guard<std::mutex> hold(lock);
            std::string rows = "[";
            for (const auto & row : history) {
                if (row[0] <= since)
                    continue;
                rows += rows.size() > 1 ? ",[" : "[";
                for (size_t k = 0; k < row.size(); k++)
                    rows += (k ? "," : "") + std::to_string(row[k]);
                rows += "]";
            }
            std::string famers = "[";
            for (size_t i = 0; i < hall.size(); i++) {
                const State::Famer & f = hall[i];
                famers += (i ? "," : "") + std::string("{\"generation\":") + std::to_string(f.generation) + ",\"ancestor\":" + (f.ancestor ? "true" : "false") +
                          ",\"score\":" + std::to_string(f.score) + ",\"size\":" + std::to_string(f.size) + ",\"won\":" + std::to_string(f.games.won) +
                          ",\"tied\":" + std::to_string(f.games.tied) + ",\"lost\":" + std::to_string(f.games.lost) +
                          ",\"forfeited\":" + std::to_string(f.games.forfeited) + ",\"moves\":" + std::to_string(f.games.moves) + "}";
            }
            famers += "]";
            std::string best = "[";
            for (size_t i = 0; i < top.size(); i++)
                best += (i ? "," : "") + std::string("{\"score\":") + std::to_string(top[i].score) + ",\"size\":" + std::to_string(top[i].size) +
                        ",\"won\":" + std::to_string(top[i].games.won) + ",\"tied\":" + std::to_string(top[i].games.tied) +
                        ",\"lost\":" + std::to_string(top[i].games.lost) + ",\"forfeited\":" + std::to_string(top[i].games.forfeited) +
                        ",\"moves\":" + std::to_string(top[i].games.moves) + "}";
            return "{\"running\":" + std::string(running ? "true" : "false") + ",\"message\":" + quote(message) +
                   ",\"generation\":" + std::to_string(history.empty() ? 0 : history.back()[0]) + ",\"seconds\":" + std::to_string(seconds) +
                   ",\"seed\":" + std::to_string(State::seed) + ",\"test\":" + quote(test_id < 0 ? "" : test_names[test_id]) + ",\"display\":" + quote(champion_display) + ",\"showcase\":" + std::to_string(showcase_generation) + ",\"rows\":" + rows + "],\"top\":" + best + "],\"hall\":" + famers + ",\"behavior\":" + (State::behavior_hall ? "true" : "false") + "}";
        }
        if (path == "/api/showcase") {
            std::lock_guard<std::mutex> hold(lock);
            const Showcase & s = showcase_now;
            return "{\"generation\":" + std::to_string(showcase_generation) + ",\"title\":" + quote(s.title) + ",\"style\":" + quote(s.style) +
                   ",\"width\":" + std::to_string(s.width) + ",\"height\":" + std::to_string(s.height) +
                   ",\"frames\":" + names(s.frames, (int)s.frames.size()) + ",\"notes\":" + names(s.notes, (int)s.notes.size()) +
                   ",\"text\":" + quote(s.text) + "}";
        }
        if (path == "/api/genome") {
            size_t i = number(query, "i", 0);
            std::string code;
            int id;
            {
                std::lock_guard<std::mutex> hold(lock);
                if (i >= top.size())
                    return "{\"error\":\"no such genome\"}";
                code = top[i].code;
                id = engine_id;
            }
            Engine * e = make_engine(id);
            std::string dump = e->clean_debug(&code);
            delete e;
            size_t lines = 0, cut = 0;
            while (cut < dump.size() && lines < 2000)
                cut = dump.find('\n', cut) + 1, lines++;
            if (cut && cut < dump.size())
                dump = dump.substr(0, cut) + "... (" + std::to_string(std::count(dump.begin() + cut, dump.end(), '\n')) + " more lines)\n";
            return "{\"dump\":" + quote(dump) + "}";
        }
        if (path == "/api/run") {
            alignas(256) char input[256] = {0}, output[256] = {0};
            std::string hex = param(query, "input");
            for (size_t k = 0; k + 1 < hex.size() && k / 2 < 256; k += 2)
                input[k / 2] = (char)strtol(hex.substr(k, 2).c_str(), nullptr, 16);
            size_t fires = run_top(number(query, "i", 0), input, output);
            if (fires == SIZE_MAX)
                return "{\"error\":\"no such genome\"}";
            std::string out_hex, text;
            for (int k = 0; k < 32; k++) {
                char b[4];
                snprintf(b, sizeof b, "%02x", (unsigned char)output[k]);
                out_hex += b;
            }
            for (int k = 0; k < 256 && output[k]; k++)
                text += isprint((unsigned char)output[k]) ? output[k] : '.';
            return "{\"output\":" + quote(out_hex) + ",\"text\":" + quote(text) + ",\"fires\":" + std::to_string(fires) +
                   ",\"capped\":" + (fires == State::max_runtime ? "true" : "false") + "}";
        }
        if (path == "/api/play") {
            // board uses _ for empty; the genome always sees itself as X, like run_as_x()
            std::string board = param(query, "board");
            char mark = param(query, "mark", "X") == "O" ? 'O' : 'X';
            alignas(256) char input[256] = {0}, output[256] = {0};
            for (int k = 0; k < 9; k++) {
                char c = k < (int)board.size() ? board[k] : '_';
                c = c == 'X' || c == 'O' ? c : ' ';
                if (mark == 'O' && c != ' ')
                    c = c == 'X' ? 'O' : 'X';
                input[k] = c;
            }
            size_t fires = run_top(number(query, "i", 0), input, output);
            if (fires == SIZE_MAX)
                return "{\"error\":\"no such genome\"}";
            return "{\"move\":" + std::to_string((unsigned char)output[0]) + ",\"fires\":" + std::to_string(fires) +
                   ",\"capped\":" + (fires == State::max_runtime ? "true" : "false") + "}";
        }
        return "";
    }

    // A top genome's whole debug() text, which -a and the ancestor picker read back
    std::string download(const std::string & query) {
        size_t i = number(query, "i", 0);
        std::string code;
        int id;
        {
            std::lock_guard<std::mutex> hold(lock);
            if (i >= top.size())
                return "";
            code = top[i].code;
            id = engine_id;
        }
        Engine * e = make_engine(id);
        std::string text = e->debug(&code);
        delete e;
        return text;
    }

    void reply(int client, const std::string & status, const std::string & type, const std::string & body, const std::string & extra = "") {
        std::string head = "HTTP/1.1 " + status + "\r\nContent-Type: " + type + "\r\nContent-Length: " + std::to_string(body.size()) +
                           "\r\nCache-Control: no-store\r\n" + extra + "Connection: close\r\n\r\n";
        std::string all = head + body;
        for (size_t sent = 0; sent < all.size();) {
            ssize_t n = write(client, all.data() + sent, all.size() - sent);
            if (n <= 0)
                break;
            sent += n;
        }
    }
}

int main(int argc, char * argv[]) {
    int port = 8080;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-w") && i + 1 < argc)
            State::worker_threads = strtoull(argv[++i], nullptr, 10);
        else
            port = atoi(argv[i]);
    }
    std::string here = argv[0];
    here = here.substr(0, here.rfind('/') + 1);
    std::ifstream file(here + "web/index.html");
    if (!file)
        file.open("web/index.html");
    std::stringstream page;
    page << file.rdbuf();
    if (std::filesystem::is_directory(here + "ancestors"))
        ancestor_dir = here + "ancestors";
    if (page.str().empty()) {
        fprintf(stderr, "couldn't read web/index.html (run from the repo or next to it)\n");
        return 1;
    }

    signal(SIGPIPE, SIG_IGN);
    int server = socket(AF_INET, SOCK_STREAM, 0);
    int yes = 1;
    setsockopt(server, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof yes);
    sockaddr_in address = {};
    address.sin_family = AF_INET;
    address.sin_port = htons(port);
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);   // this machine only
    if (bind(server, (sockaddr *)&address, sizeof address) || listen(server, 16)) {
        perror("couldn't listen");
        return 1;
    }
    printf("Evolution Engine: open http://localhost:%d\n", port);
    fflush(stdout);

    while (true) {
        int client = accept(server, nullptr, nullptr);
        if (client < 0)
            continue;
        std::string request;
        char buffer[65536];
        while (request.find("\r\n\r\n") == std::string::npos && request.size() < 65536) {
            ssize_t n = read(client, buffer, sizeof buffer);
            if (n <= 0)
                break;
            request.append(buffer, n);
        }
        size_t head_end = request.find("\r\n\r\n");
        std::string headers = request.substr(0, head_end), body;
        std::transform(headers.begin(), headers.end(), headers.begin(), [](unsigned char c) { return std::tolower(c); });
        size_t length_at = headers.find("\r\ncontent-length:");
        if (head_end != std::string::npos && length_at != std::string::npos) {
            size_t length = std::min<size_t>(strtoull(headers.c_str() + length_at + 17, nullptr, 10), 1 << 28);
            body = request.substr(head_end + 4);
            while (body.size() < length) {
                ssize_t n = read(client, buffer, std::min(sizeof buffer, length - body.size()));
                if (n <= 0)
                    break;
                body.append(buffer, n);
            }
            body.resize(std::min(body.size(), length));
        }
        std::string target = request.substr(0, request.find("\r\n"));
        size_t space = target.find(' ');
        target = space == std::string::npos ? "" : target.substr(space + 1, target.find(' ', space + 1) - space - 1);
        std::string path = target.substr(0, target.find('?')), query = target.find('?') == std::string::npos ? "" : target.substr(target.find('?') + 1);
        if (path == "/" || path == "/index.html")
            reply(client, "200 OK", "text/html; charset=utf-8", page.str());
        else if (path == "/download") {
            std::string text = download(query);
            if (text.empty())
                reply(client, "404 Not Found", "text/plain", "no such genome");
            else
                reply(client, "200 OK", "text/plain; charset=utf-8", text, "Content-Disposition: attachment; filename=\"genome.txt\"\r\n");
        }
        else if (std::string json = api(path, query, body); !json.empty())
            reply(client, "200 OK", "application/json", json);
        else
            reply(client, "404 Not Found", "text/plain", "not found");
        close(client);
    }
}
