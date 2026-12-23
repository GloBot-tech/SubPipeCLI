// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

#include "core/types.hpp"
#include <string>
#include <vector>

namespace spc {

// Strict centisecond floor truncation (never rounded) to match video frame boundaries.
std::string format_ass_time(double seconds);

std::string escape_ass_text(const std::string& raw);

std::string build_ass_document(
    const std::vector<SubtitleCue>& cues,
    int video_width,
    int video_height,
    bool keep_empty_placeholders = true
);

void write_ass_file(
    const std::string& output_path,
    const std::vector<SubtitleCue>& cues,
    int video_width,
    int video_height,
    bool keep_empty_placeholders = true
);

}  // namespace spc
