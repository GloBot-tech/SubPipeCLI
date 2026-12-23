// SPDX-License-Identifier: AGPL-3.0-or-later
#include "ocr/ocr_lang.hpp"

#include <algorithm>
#include <cctype>
#include <set>
#include <sstream>
#include <stdexcept>

namespace spc {
namespace {

const LanguageSpec kLanguages[] = {
    // Supported by both Apple Vision and unified PP-OCRv6 (small/medium)
    {"ja",      "ja-JP",   "Japanese",              true},
    {"zh-Hans", "zh-Hans", "Simplified Chinese",    true},
    {"zh-Hant", "zh-Hant", "Traditional Chinese",   true},
    {"en",      "en-US",   "English",               true},
    {"fr",      "fr-FR",   "French",                true},
    {"de",      "de-DE",   "German",                true},
    {"es",      "es-ES",   "Spanish",               true},
    {"it",      "it-IT",   "Italian",               true},
    {"pt",      "pt-BR",   "Portuguese",            true},
    {"nl",      "nl-NL",   "Dutch",                 true},
    {"pl",      "pl-PL",   "Polish",                true},
    {"cs",      "cs-CZ",   "Czech",                 true},
    {"da",      "da-DK",   "Danish",                true},
    {"fi",      "fi-FI",   "Finnish",               true},
    {"sv",      "sv-SE",   "Swedish",               true},
    {"no",      "no-NO",   "Norwegian",             true},
    {"ro",      "ro-RO",   "Romanian",              true},
    {"tr",      "tr-TR",   "Turkish",               true},
    {"id",      "id-ID",   "Indonesian",            true},
    {"ms",      "ms-MY",   "Malay",                 true},
    {"vi",      "vi-VT",   "Vietnamese",            true},

    // Additional PP-OCRv6 Latin-script languages (no native Apple Vision tag on macOS)
    {"hu",      nullptr,   "Hungarian",             true},
    {"sk",      nullptr,   "Slovak",                true},
    {"sl",      nullptr,   "Slovenian",             true},
    {"hr",      nullptr,   "Croatian",              true},
    {"ca",      nullptr,   "Catalan",               true},
    {"eu",      nullptr,   "Basque",                true},
    {"gl",      nullptr,   "Galician",              true},
    {"is",      nullptr,   "Icelandic",             true},
    {"lt",      nullptr,   "Lithuanian",            true},
    {"lv",      nullptr,   "Latvian",               true},
    {"et",      nullptr,   "Estonian",              true},
    {"sq",      nullptr,   "Albanian",              true},
    {"af",      nullptr,   "Afrikaans",             true},
    {"sw",      nullptr,   "Swahili",               true},
    {"tl",      nullptr,   "Tagalog",               true},
    {"az",      nullptr,   "Azerbaijani",           true},
    {"uz",      nullptr,   "Uzbek",                 true},
    {"cy",      nullptr,   "Welsh",                 true},
    {"ga",      nullptr,   "Irish",                 true},
    {"mt",      nullptr,   "Maltese",               true},
    {"la",      nullptr,   "Latin",                 true},

    // Apple Vision only (outside PP-OCRv6 unified 50-language CJK+Latin model)
    {"ko",       "ko-KR",    "Korean",              false},
    {"ru",       "ru-RU",    "Russian",             false},
    {"uk",       "uk-UA",    "Ukrainian",           false},
    {"th",       "th-TH",    "Thai",                false},
    {"ar",       "ar-SA",    "Arabic",              false},
    {"hi",       "hi-IN",    "Hindi",               false},
    {"mr",       "mr-IN",    "Marathi",             false},
    {"yue-Hans", "yue-Hans", "Cantonese (Simp.)",   false},
    {"yue-Hant", "yue-Hant", "Cantonese (Trad.)",   false},
};

struct AliasEntry {
    const char* alias;
    const char* canonical;
};

const AliasEntry kAliases[] = {
    {"ja-jp",       "ja"},
    {"jp",          "ja"},
    {"jpn",         "ja"},
    {"japan",       "ja"},
    {"zh",          "zh-Hans"},
    {"zh-cn",       "zh-Hans"},
    {"zh-sg",       "zh-Hans"},
    {"ch",          "zh-Hans"},
    {"chs",         "zh-Hans"},
    {"zh-tw",       "zh-Hant"},
    {"zh-hk",       "zh-Hant"},
    {"zh-mo",       "zh-Hant"},
    {"cht",         "zh-Hant"},
    {"chinese_cht", "zh-Hant"},
    {"en-us",       "en"},
    {"en-gb",       "en"},
    {"en-au",       "en"},
    {"fr-fr",       "fr"},
    {"de-de",       "de"},
    {"es-es",       "es"},
    {"it-it",       "it"},
    {"pt-br",       "pt"},
    {"pt-pt",       "pt"},
    {"nl-nl",       "nl"},
    {"pl-pl",       "pl"},
    {"cs-cz",       "cs"},
    {"da-dk",       "da"},
    {"fi-fi",       "fi"},
    {"sv-se",       "sv"},
    {"no-no",       "no"},
    {"nb-no",       "no"},
    {"nn-no",       "no"},
    {"ro-ro",       "ro"},
    {"tr-tr",       "tr"},
    {"id-id",       "id"},
    {"ms-my",       "ms"},
    {"vi-vn",       "vi"},
    {"vi-vt",       "vi"},
    {"ko-kr",       "ko"},
    {"korean",      "ko"},
    {"ru-ru",       "ru"},
    {"uk-ua",       "uk"},
    {"th-th",       "th"},
    {"ar-sa",       "ar"},
    {"ars-sa",      "ar"},
    {"hi-in",       "hi"},
    {"mr-in",       "mr"},
};

std::string trim(const std::string& s) {
    size_t a = 0;
    while (a < s.size() && std::isspace(static_cast<unsigned char>(s[a]))) ++a;
    size_t b = s.size();
    while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1]))) --b;
    return s.substr(a, b - a);
}

std::string to_lower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
}

const LanguageSpec* lookup_canonical(const std::string& code_lower) {
    for (const auto& spec : kLanguages) {
        if (to_lower(spec.code) == code_lower) return &spec;
    }
    return nullptr;
}

const LanguageSpec* lookup_token(const std::string& raw_token) {
    const std::string lower = to_lower(raw_token);
    if (const auto* spec = lookup_canonical(lower)) return spec;
    for (const auto& entry : kAliases) {
        if (lower == entry.alias) {
            return lookup_canonical(to_lower(entry.canonical));
        }
    }
    return nullptr;
}

}  // namespace

std::vector<LanguageSpec> parse_languages(const std::vector<std::string>& tokens) {
    if (tokens.empty()) {
        throw std::invalid_argument(
            "At least one OCR language must be specified via --lang (run --help for supported languages)");
    }
    std::vector<LanguageSpec> out;
    std::set<std::string> seen;
    for (const auto& raw : tokens) {
        const std::string tok = trim(raw);
        if (tok.empty()) {
            throw std::invalid_argument(
                "Empty language token in --lang (run --help for supported languages)");
        }
        const LanguageSpec* spec = lookup_token(tok);
        if (!spec) {
            throw std::invalid_argument(
                "Unsupported language '" + tok + "' in --lang (run --help for supported languages)");
        }
        if (seen.insert(spec->code).second) {
            out.push_back(*spec);
        }
    }
    if (out.empty()) {
        throw std::invalid_argument(
            "At least one OCR language must be specified via --lang (run --help for supported languages)");
    }
    return out;
}

std::vector<LanguageSpec> parse_languages(const std::string& raw) {
    const std::string trimmed = trim(raw);
    if (trimmed.empty()) {
        throw std::invalid_argument(
            "At least one OCR language must be specified via --lang (run --help for supported languages)");
    }
    std::vector<std::string> tokens;
    size_t start = 0;
    while (true) {
        const size_t comma = trimmed.find(',', start);
        if (comma == std::string::npos) {
            tokens.push_back(trimmed.substr(start));
            break;
        }
        tokens.push_back(trimmed.substr(start, comma - start));
        start = comma + 1;
    }
    return parse_languages(tokens);
}

std::vector<std::string> resolve_vision_languages(const std::vector<LanguageSpec>& langs) {
    if (langs.empty()) {
        throw std::invalid_argument("At least one OCR language must be specified for Apple Vision");
    }
    std::vector<std::string> tags;
    tags.reserve(langs.size());
    for (const auto& spec : langs) {
        if (!spec.vision_tag) {
            throw std::invalid_argument(
                std::string("Language '") + spec.code + "' (" + spec.name +
                ") is not supported by Apple Vision on macOS. Use --ocr ppocr or run --help.");
        }
        tags.emplace_back(spec.vision_tag);
    }
    return tags;
}

void validate_ppocr_v6_languages(const std::vector<LanguageSpec>& langs) {
    if (langs.empty()) {
        throw std::invalid_argument("At least one OCR language must be specified for PP-OCRv6");
    }
    for (const auto& spec : langs) {
        if (!spec.ppocr_v6) {
            throw std::invalid_argument(
                std::string("Language '") + spec.code + "' (" + spec.name +
                ") is outside PP-OCRv6's unified 50-language CJK+Latin model. "
                "On Apple Silicon macOS use --ocr vision, or run --help for supported languages.");
        }
    }
}

std::string join_language_codes(const std::vector<LanguageSpec>& langs) {
    std::ostringstream oss;
    for (size_t i = 0; i < langs.size(); ++i) {
        if (i > 0) oss << ',';
        oss << langs[i].code;
    }
    return oss.str();
}

std::string format_supported_languages_help() {
    std::ostringstream oss;
    oss << "\nSupported Languages (--lang, comma-separated in priority order; e.g. ja,en or zh-Hans,en):\n"
        << "  Vision + PP-OCRv6 (cross-platform CJK & Latin):\n"
        << "    ja (ja-JP/japan), zh-Hans (zh/zh-CN/ch), zh-Hant (zh-TW/zh-HK/chinese_cht),\n"
        << "    en (en-US/en-GB), fr, de, es, it, pt (pt-BR/pt-PT), nl, pl, cs, da, fi,\n"
        << "    sv, no (nb-NO/nn-NO), ro, tr, id, ms, vi (vi-VN/vi-VT)\n"
        << "  PP-OCRv6 Latin (use --ocr ppocr):\n"
        << "    hu, sk, sl, hr, ca, eu, gl, is, lt, lv, et, sq, af, sw, tl, az, uz, cy, ga, mt, la\n"
        << "  Apple Vision only (macOS, use --ocr vision):\n"
        << "    ko (ko-KR/korean), ru, uk, th, ar, hi, mr, yue-Hans, yue-Hant\n"
        << "  Note: PP-OCRv6 (small/medium) uses one unified multilingual model (50 languages);\n"
        << "        --lang validates coverage and keeps the exact priority order aligned with Apple Vision.\n";
    return oss.str();
}

}  // namespace spc
