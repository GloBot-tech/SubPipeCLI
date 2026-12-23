// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

#include <string>
#include <vector>

namespace spc {

struct LanguageSpec {
    const char* code = "";         // Canonical short code (e.g. "ja", "zh-Hans", "en")
    const char* vision_tag = nullptr; // Apple Vision BCP-47 tag (nullptr if unsupported by Vision)
    const char* name = "";         // Human-readable name
    bool ppocr_v6 = false;         // Supported by unified PP-OCRv6 small/medium models
};

// Parses a comma-separated, priority-ordered language list (e.g. "ja,en" or "zh-Hans,en").
// Rejects empty input or unknown/empty tokens. Deduplicates while preserving first-seen order.
std::vector<LanguageSpec> parse_languages(const std::string& raw);

// Validates and parses a pre-split vector of language tokens, preserving order.
std::vector<LanguageSpec> parse_languages(const std::vector<std::string>& tokens);

// Resolves ordered Apple Vision BCP-47 recognitionLanguages tags.
// Throws if any requested language is not supported by Apple Vision.
std::vector<std::string> resolve_vision_languages(const std::vector<LanguageSpec>& langs);

// Validates that every requested language is covered by unified PP-OCRv6 (small/medium).
// Throws with a clear explanation if any language is outside PP-OCRv6's 50-language CJK+Latin set.
void validate_ppocr_v6_languages(const std::vector<LanguageSpec>& langs);

// Returns a formatted language list table for `--help`.
std::string format_supported_languages_help();

// Formats canonical codes as a comma-separated string (e.g. "ja,en").
std::string join_language_codes(const std::vector<LanguageSpec>& langs);

}  // namespace spc
