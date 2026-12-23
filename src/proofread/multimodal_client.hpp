// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

#include "core/types.hpp"
#include "proofread/env_loader.hpp"
#include <cstdint>
#include <map>
#include <nlohmann/json.hpp>
#include <string>
#include <vector>

namespace spc {

struct ProofreadItem {
    int id = 0;
    std::string draft;
};

struct ProofreadSummary {
    int requested_cues = 0;
    int updated_cues = 0;
    int failed_batches = 0;
    int total_batches = 0;
};

std::string base64_encode(const uint8_t* data, size_t len);

nlohmann::json build_openai_request_json(
    const LlmConfig& cfg,
    const std::string& image_base64,
    const std::vector<ProofreadItem>& items
);

nlohmann::json build_gemini_request_json(
    const std::string& image_base64,
    const std::vector<ProofreadItem>& items
);

// Parses model response JSON strictly against allowed_ids. Returns id -> corrected text.
std::map<int, std::string> parse_proofread_response(
    const std::string& provider,
    const std::string& response_body,
    const std::vector<int>& allowed_ids
);

// Proofreads cue text in batches using in-memory anchor JPEGs.
// Timestamps (start_sec, end_sec) are strictly immutable.
ProofreadSummary proofread_cues(std::vector<SubtitleCue>& cues, const LlmConfig& cfg);

}  // namespace spc
