// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

#include <string>

namespace spc {

struct SetupOcrOptions {
    std::string tier;    // "small" | "medium" (empty -> interactive prompt)
    std::string mirror;  // "hf" | "modelscope" (empty -> interactive prompt)
    std::string out_dir; // empty -> resolve_default_ocr_dir()
    bool assume_yes = false;
};

int run_setup_ocr(const SetupOcrOptions& opts);

}  // namespace spc
