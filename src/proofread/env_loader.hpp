// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

#include <string>

namespace spc {

enum class ProofreadScope {
    All,
    LowConf
};

struct LlmConfig {
    std::string provider;  // "openai" | "gemini"
    std::string base_url;
    std::string api_key;
    std::string model;
    int batch_size = 12;
    int concurrency = 2;
    ProofreadScope scope = ProofreadScope::All;
    int timeout_sec = 60;
};

// Loads and validates multimodal API settings from a .env file.
LlmConfig load_llm_env(const std::string& env_path);

}  // namespace spc
