// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

#include <string>
#include <vector>

namespace spc {

struct SetupOcrOptions {
    std::string tier;    // "small" | "medium" (empty -> interactive prompt)
    std::string mirror;  // "hf" | "modelscope" (empty -> interactive prompt)
    std::string out_dir; // empty -> resolve_default_ocr_dir()
    bool assume_yes = false;
};

// Extracts the PostProcess.character_dict sequence from a PaddleX/PP-OCRv6 inference.yml.
bool extract_character_dict_from_yaml(
    const std::string& yaml_text,
    std::vector<std::string>& out_tokens
);

int run_setup_ocr(const SetupOcrOptions& opts);

}  // namespace spc
