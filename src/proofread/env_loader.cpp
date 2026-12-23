// SPDX-License-Identifier: AGPL-3.0-or-later
#include "proofread/env_loader.hpp"
#include "core/types.hpp"

#include <algorithm>
#include <cctype>
#include <fstream>
#include <map>
#include <stdexcept>

namespace spc {
namespace {

std::string trim(const std::string& s) {
    size_t a = 0;
    while (a < s.size() && std::isspace(static_cast<unsigned char>(s[a]))) ++a;
    size_t b = s.size();
    while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1]))) --b;
    return s.substr(a, b - a);
}

std::string strip_quotes(const std::string& s) {
    if (s.size() >= 2 &&
        ((s.front() == '"' && s.back() == '"') || (s.front() == '\'' && s.back() == '\''))) {
        return s.substr(1, s.size() - 2);
    }
    return s;
}

std::string to_lower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
}

int parse_pos_int(const std::string& raw, const std::string& key, int lo, int hi) {
    size_t pos = 0;
    int val = std::stoi(raw, &pos);
    if (pos != raw.size() || val < lo || val > hi) {
        throw std::invalid_argument(key + " must be an integer in [" + std::to_string(lo) + ", " + std::to_string(hi) + "]");
    }
    return val;
}

}  // namespace

LlmConfig load_llm_env(const std::string& env_path) {
    std::ifstream in(path_from_utf8(env_path));
    if (!in) {
        throw std::runtime_error("Cannot open .env file: " + env_path +
                                 " (copy .env.example to create your configuration file)");
    }

    std::map<std::string, std::string> kv;
    std::string line;
    while (std::getline(in, line)) {
        std::string t = trim(line);
        if (t.empty() || t.front() == '#') continue;
        if (t.rfind("export ", 0) == 0) t = trim(t.substr(7));
        const size_t eq = t.find('=');
        if (eq == std::string::npos) continue;
        std::string key = trim(t.substr(0, eq));
        std::string val = strip_quotes(trim(t.substr(eq + 1)));
        if (!key.empty()) kv[key] = val;
    }

    auto get = [&](const char* k) -> std::string {
        auto it = kv.find(k);
        return (it == kv.end()) ? "" : it->second;
    };

    LlmConfig cfg;
    cfg.provider = to_lower(get("SUBPIPECLI_API_PROVIDER"));
    if (cfg.provider.empty()) cfg.provider = "openai";
    if (cfg.provider != "openai" && cfg.provider != "gemini") {
        throw std::invalid_argument("SUBPIPECLI_API_PROVIDER must be 'openai' or 'gemini', got: " + cfg.provider);
    }

    cfg.base_url = get("SUBPIPECLI_API_BASE_URL");
    if (cfg.base_url.empty()) {
        cfg.base_url = (cfg.provider == "gemini")
            ? "https://generativelanguage.googleapis.com/v1beta"
            : "https://api.openai.com/v1";
    }
    while (!cfg.base_url.empty() && cfg.base_url.back() == '/') {
        cfg.base_url.pop_back();
    }

    cfg.api_key = get("SUBPIPECLI_API_KEY");
    if (cfg.api_key.empty()) {
        throw std::invalid_argument("SUBPIPECLI_API_KEY is missing or empty in " + env_path +
                                    " (see .env.example)");
    }

    cfg.model = get("SUBPIPECLI_API_MODEL");
    if (cfg.model.empty()) {
        throw std::invalid_argument("SUBPIPECLI_API_MODEL is missing or empty in " + env_path +
                                    " (see .env.example)");
    }

    if (std::string v = get("SUBPIPECLI_API_BATCH_SIZE"); !v.empty()) {
        cfg.batch_size = parse_pos_int(v, "SUBPIPECLI_API_BATCH_SIZE", 1, 32);
    }
    if (std::string v = get("SUBPIPECLI_API_CONCURRENCY"); !v.empty()) {
        cfg.concurrency = parse_pos_int(v, "SUBPIPECLI_API_CONCURRENCY", 1, 16);
    }
    if (std::string v = get("SUBPIPECLI_API_TIMEOUT_SEC"); !v.empty()) {
        cfg.timeout_sec = parse_pos_int(v, "SUBPIPECLI_API_TIMEOUT_SEC", 5, 600);
    }
    if (std::string v = to_lower(get("SUBPIPECLI_API_SCOPE")); !v.empty()) {
        if (v == "all") cfg.scope = ProofreadScope::All;
        else if (v == "low_conf" || v == "low-conf") cfg.scope = ProofreadScope::LowConf;
        else throw std::invalid_argument("SUBPIPECLI_API_SCOPE must be 'all' or 'low_conf'");
    }

    return cfg;
}

}  // namespace spc
