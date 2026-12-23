// SPDX-License-Identifier: AGPL-3.0-or-later
#include "ocr/ocr_engine.hpp"
#include "ocr/ocr_lang.hpp"
#include "ocr/ppocr_loader.hpp"

#include <cstdlib>
#include <filesystem>
#include <stdexcept>

namespace spc {

#if defined(__APPLE__)
std::unique_ptr<OcrEngine> create_vision_ocr_engine(
    const std::vector<std::string>& vision_tags,
    bool auto_detect_language
);
#endif

std::string resolve_default_ocr_dir() {
#if defined(_WIN32)
    if (const wchar_t* env = _wgetenv(L"SUBPIPECLI_OCR_DIR"); env && env[0] != L'\0') {
        return path_to_utf8(std::filesystem::path(env));
    }
    if (const wchar_t* local = _wgetenv(L"LOCALAPPDATA"); local && local[0] != L'\0') {
        return path_to_utf8(std::filesystem::path(local) / L"SubPipeCLI" / L"ocr");
    }
    return "ocr";
#else
    if (const char* env = std::getenv("SUBPIPECLI_OCR_DIR"); env && env[0] != '\0') {
        return std::string(env);
    }
    if (const char* xdg = std::getenv("XDG_DATA_HOME"); xdg && xdg[0] != '\0') {
        return (std::filesystem::path(xdg) / "subpipecli" / "ocr").string();
    }
    if (const char* home = std::getenv("HOME"); home && home[0] != '\0') {
        return (std::filesystem::path(home) / ".local" / "share" / "subpipecli" / "ocr").string();
    }
    return "ocr";
#endif
}

std::unique_ptr<OcrEngine> create_ocr_engine(const OcrOptions& options) {
    const auto parsed_langs = parse_languages(options.languages);

    OcrBackendMode chosen = options.backend;
    if (chosen == OcrBackendMode::Auto) {
#if defined(__APPLE__) && defined(__aarch64__)
        chosen = OcrBackendMode::Vision;
#else
        chosen = OcrBackendMode::Ppocr;
#endif
    }

    if (chosen == OcrBackendMode::Vision) {
#if defined(__APPLE__)
        const auto vision_tags = resolve_vision_languages(parsed_langs);
        return create_vision_ocr_engine(vision_tags, options.auto_detect_language);
#else
        throw std::runtime_error("Apple Vision OCR is only available on macOS. Use --ocr ppocr.");
#endif
    }

    validate_ppocr_v6_languages(parsed_langs);

    const std::string dir = options.ocr_dir.empty() ? resolve_default_ocr_dir() : options.ocr_dir;
    return create_ppocr_engine(dir, options.device);
}

}  // namespace spc
