#pragma once
#include <string>
#include <vector>
#include <fstream>
#include <sstream>
#include <cstdio>
#include <cstdlib>

// One of Jev's pick-one questions. Options are sent as o0, o1, ... with the text as their description
struct JevQuestion {
    std::string name, question;
    std::vector<std::string> options;   // at most 255
};

inline std::string jev_quote(const std::string & s) {
    std::string out = "\"";
    for (char c : s) {
        if ((unsigned char)c < 0x20) { out += ' '; continue; }
        if (c == '"' || c == '\\') out += '\\';
        out += c;
    }
    return out + "\"";
}

// Position just past `"key":` at or after `from`, npos if missing
inline size_t jev_find(const std::string & json, const std::string & key, size_t from) {
    std::string quoted = "\"" + key + "\"";
    for (size_t at = json.find(quoted, from); at != std::string::npos; at = json.find(quoted, at + 1)) {
        size_t colon = json.find_first_not_of(" \t\r\n", at + quoted.size());
        if (colon != std::string::npos && json[colon] == ':')
            return colon + 1;
    }
    return std::string::npos;
}

inline std::string jev_api_key() {
    if (const char * key = getenv("TYPESAFE_API_KEY"))
        return key;
    std::ifstream env(".env");
    for (std::string line; std::getline(env, line); )
        if (line.rfind("TYPESAFE_API_KEY=", 0) == 0)
            return line.substr(17, line.find_last_not_of(" \r\n\"'") - 16);
    return "";
}

[[noreturn]] inline void jev_fail(const std::string & why) {
    fprintf(stderr, "jev: %s\n", why.c_str());
    exit(1);
}

// Sends one request through curl (the key goes in on stdin, never on a command line) and returns odds per question
inline std::vector<std::vector<float>> jev_send(const std::string & state, const std::vector<JevQuestion> & questions) {
    {
        std::ofstream out("jev_request.json");
        out << "{\n  \"model\": \"jev-latest\",\n  \"state\": " << jev_quote(state) << ",\n  \"questions\": {";
        for (size_t q = 0; q < questions.size(); q++) {
            out << (q ? "," : "") << "\n    " << jev_quote(questions[q].name) << ": {\"type\": \"choice\", \"instructions\": "
                << jev_quote(questions[q].question) << ", \"criteria\": {";
            for (size_t o = 0; o < questions[q].options.size(); o++)
                out << (o ? ", " : "") << "\"o" << o << "\": " << jev_quote(questions[q].options[o]);
            out << "}}";
        }
        out << "\n  }\n}\n";
    }

    std::remove("jev_response.json");
    static const std::string key = jev_api_key();
    if (key.empty())
        jev_fail("set TYPESAFE_API_KEY or add it to .env");
    FILE * curl = popen("curl -sS --fail-with-body --retry 2 --max-time 60 -H @- -H 'Content-Type: application/json' "
                        "--data-binary @jev_request.json -o jev_response.json https://api.typesafe.ai/v1/systemone", "w");
    if (!curl)
        jev_fail("couldn't start curl");
    fprintf(curl, "Authorization: Bearer %s\n", key.c_str());
    int status = pclose(curl);
    std::stringstream body;
    body << std::ifstream("jev_response.json").rdbuf();
    std::string response = body.str();
    if (status != 0)
        jev_fail("request failed: " + response);

    std::vector<std::vector<float>> odds;
    size_t answers = jev_find(response, "answers", 0);
    for (const JevQuestion & q : questions) {
        size_t at = jev_find(response, "probabilities", jev_find(response, q.name, answers));
        if (answers == std::string::npos || at == std::string::npos)
            jev_fail("no answer for " + q.name + ": " + response);
        odds.emplace_back(q.options.size(), 0.0f);
        size_t end = response.find('}', at);
        for (size_t k = response.find("\"o", at); k < end; k = response.find("\"o", k + 1)) {
            size_t o = strtoul(response.c_str() + k + 2, nullptr, 10);
            if (o < q.options.size())
                odds.back()[o] = strtof(response.c_str() + response.find(':', k) + 1, nullptr);
        }
    }
    return odds;
}

// Batches the questions into as few requests as fit Jev's context (about 2.5 characters per token, 64k tokens per request)
inline std::vector<std::vector<float>> jev_ask(const std::string & state, const std::vector<JevQuestion> & questions) {
    std::vector<std::vector<float>> odds;
    std::vector<JevQuestion> batch;
    size_t chars = 0;
    for (size_t q = 0; q <= questions.size(); q++) {
        size_t size = 0;
        if (q < questions.size())
            for (const std::string & o : questions[q].options)
                size += o.size() + 12;
        if (!batch.empty() && (q == questions.size() || chars + size > 100000)) {
            for (std::vector<float> & row : jev_send(state, batch))
                odds.push_back(std::move(row));
            batch.clear();
            chars = 0;
        }
        if (q < questions.size()) {
            batch.push_back(questions[q]);
            chars += size + questions[q].question.size();
        }
    }
    return odds;
}
