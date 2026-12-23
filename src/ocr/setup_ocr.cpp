// SPDX-License-Identifier: AGPL-3.0-or-later
#include "ocr/setup_ocr.hpp"
#include "ocr/ocr_engine.hpp"

#include <cstdint>
#include <curl/curl.h>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

namespace spc {
namespace fs = std::filesystem;
namespace {

size_t write_file_cb(void* ptr, size_t size, size_t nmemb, void* userdata) {
    auto* out = static_cast<std::ofstream*>(userdata);
    out->write(static_cast<const char*>(ptr), static_cast<std::streamsize>(size * nmemb));
    return out->good() ? (size * nmemb) : 0;
}

bool download_file(const std::string& url, const fs::path& dest) {
    CURL* curl = curl_easy_init();
    if (!curl) return false;
    std::ofstream out(dest, std::ios::binary | std::ios::trunc);
    if (!out) {
        curl_easy_cleanup(curl);
        return false;
    }
    curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(curl, CURLOPT_FAILONERROR, 1L);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, 300L);
    curl_easy_setopt(curl, CURLOPT_USERAGENT, "SubPipeCLI/0.1");
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, write_file_cb);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &out);
    CURLcode rc = curl_easy_perform(curl);
    curl_easy_cleanup(curl);
    out.close();
    if (rc != CURLE_OK) {
        std::error_code ec;
        fs::remove(dest, ec);
        std::cerr << "Download failed (" << curl_easy_strerror(rc) << "): " << url << "\n";
        return false;
    }
    return true;
}

void append_utf8(std::string& out, uint32_t cp) {
    if (cp <= 0x7Fu) {
        out.push_back(static_cast<char>(cp));
    } else if (cp <= 0x7FFu) {
        out.push_back(static_cast<char>(0xC0u | (cp >> 6)));
        out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    } else if (cp <= 0xFFFFu) {
        out.push_back(static_cast<char>(0xE0u | (cp >> 12)));
        out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    } else if (cp <= 0x10FFFFu) {
        out.push_back(static_cast<char>(0xF0u | (cp >> 18)));
        out.push_back(static_cast<char>(0x80u | ((cp >> 12) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    }
}

bool parse_hex_uint(const std::string& s, size_t pos, size_t len, uint32_t& out) {
    if (pos + len > s.size()) return false;
    uint32_t v = 0;
    for (size_t i = 0; i < len; ++i) {
        const char c = s[pos + i];
        uint32_t d = 0;
        if (c >= '0' && c <= '9') d = static_cast<uint32_t>(c - '0');
        else if (c >= 'a' && c <= 'f') d = static_cast<uint32_t>(10 + (c - 'a'));
        else if (c >= 'A' && c <= 'F') d = static_cast<uint32_t>(10 + (c - 'A'));
        else return false;
        v = (v << 4) | d;
    }
    out = v;
    return true;
}

std::string parse_yaml_scalar(const std::string& raw) {
    size_t start = 0;
    while (start < raw.size() && (raw[start] == ' ' || raw[start] == '\t')) ++start;
    size_t end = raw.size();
    while (end > start && (raw[end - 1] == ' ' || raw[end - 1] == '\t' || raw[end - 1] == '\r')) --end;
    if (start >= end) return "";

    const char quote = raw[start];
    if (quote == '\'' && end - start >= 2 && raw[end - 1] == '\'') {
        std::string res;
        res.reserve(end - start - 2);
        for (size_t i = start + 1; i + 1 < end; ++i) {
            if (raw[i] == '\'' && i + 2 < end && raw[i + 1] == '\'') {
                res.push_back('\'');
                ++i;
            } else {
                res.push_back(raw[i]);
            }
        }
        return res;
    }

    if (quote == '"' && end - start >= 2 && raw[end - 1] == '"') {
        std::string res;
        res.reserve(end - start - 2);
        for (size_t i = start + 1; i + 1 < end; ++i) {
            if (raw[i] == '\\' && i + 2 < end) {
                const char esc = raw[++i];
                uint32_t cp = 0;
                switch (esc) {
                    case '\\': res.push_back('\\'); break;
                    case '"':  res.push_back('"'); break;
                    case '/':  res.push_back('/'); break;
                    case 'n':  res.push_back('\n'); break;
                    case 'r':  res.push_back('\r'); break;
                    case 't':  res.push_back('\t'); break;
                    case '0':  res.push_back('\0'); break;
                    case 'x':
                        if (parse_hex_uint(raw, i + 1, 2, cp)) { append_utf8(res, cp); i += 2; }
                        else { res.push_back(esc); }
                        break;
                    case 'u':
                        if (parse_hex_uint(raw, i + 1, 4, cp)) { append_utf8(res, cp); i += 4; }
                        else { res.push_back(esc); }
                        break;
                    case 'U':
                        if (parse_hex_uint(raw, i + 1, 8, cp)) { append_utf8(res, cp); i += 8; }
                        else { res.push_back(esc); }
                        break;
                    default:
                        res.push_back(esc);
                        break;
                }
            } else {
                res.push_back(raw[i]);
            }
        }
        return res;
    }

    return raw.substr(start, end - start);
}

bool write_dict_from_yaml_file(const fs::path& yaml_path, const fs::path& dict_path, size_t& out_count) {
    std::ifstream in(yaml_path, std::ios::binary);
    if (!in) return false;
    std::ostringstream ss;
    ss << in.rdbuf();
    std::vector<std::string> tokens;
    if (!extract_character_dict_from_yaml(ss.str(), tokens)) return false;

    std::ofstream out(dict_path, std::ios::binary | std::ios::trunc);
    if (!out) return false;
    for (const auto& tok : tokens) {
        out << tok << '\n';
    }
    out_count = tokens.size();
    return out.good();
}

void print_tier_table() {
    std::cout << "\n"
              << "PP-OCRv6 Model Tier Comparison (both support 50 languages incl. JA/ZH/EN + CTC character boxes)\n"
              << "-------------------------------------------------------------------------------------------------\n"
              << "Tier    | Params  | Disk (+ORT)     | RAM / VRAM     | Official Det/Rec | Recommended Hardware\n"
              << "-------------------------------------------------------------------------------------------------\n"
              << "small   | ~7.7M   | ~30-35 (+20-50) | ~300-500 MB    | 84.1% / 81.3%    | Modern CPU (AVX2/ARM64)\n"
              << "        |         | MB              |                |                  | or entry GPU (>= 1 GB VRAM)\n"
              << "medium  | ~34.5M  | ~135-145        | ~600 MB-1.2 GB | 86.2% / 83.2%    | Discrete GPU (>= 2 GB VRAM)\n"
              << "        |         | (+20-50) MB     |                |                  | or 6+ core CPU (2-3x heavier)\n"
              << "-------------------------------------------------------------------------------------------------\n"
              << "Note: PP-OCRv6_tiny excludes Japanese and is intentionally not offered as a primary tier.\n\n";
}

std::string prompt_choice(const std::string& label, const std::string& def_val) {
    std::cout << label << " [" << def_val << "]: " << std::flush;
    std::string input;
    if (!std::getline(std::cin, input) || input.empty()) return def_val;
    return input;
}

std::string detected_platform_hint() {
#if defined(__APPLE__) && defined(__aarch64__)
    return "macOS arm64 (Apple Vision works natively with zero downloads; PP-OCRv6 is optional, CoreML EP)";
#elif defined(__APPLE__)
    return "macOS x86_64 (PP-OCRv6 required; CoreML / CPU EP)";
#elif defined(_WIN32)
    return "Windows (PP-OCRv6 required; DirectML / CUDA / CPU EP)";
#else
    return "Linux (PP-OCRv6 required; CUDA / CPU EP)";
#endif
}

}  // namespace

bool extract_character_dict_from_yaml(
    const std::string& yaml_text,
    std::vector<std::string>& out_tokens
) {
    out_tokens.clear();
    std::istringstream in(yaml_text);
    std::string line;
    bool in_dict = false;
    size_t key_indent = 0;

    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        size_t indent = 0;
        while (indent < line.size() && line[indent] == ' ') ++indent;
        if (indent == line.size() || line[indent] == '#') continue;

        const std::string trimmed = line.substr(indent);
        if (!in_dict) {
            if (trimmed == "character_dict:" ||
                (trimmed.rfind("character_dict:", 0) == 0 &&
                 trimmed.find_first_not_of(" \t", 15) == std::string::npos)) {
                in_dict = true;
                key_indent = indent;
            }
            continue;
        }

        if (indent < key_indent) break;
        if (trimmed[0] == '-' && (trimmed.size() == 1 || trimmed[1] == ' ' || trimmed[1] == '\t')) {
            const std::string value_part = (trimmed.size() > 1) ? trimmed.substr(1) : "";
            out_tokens.push_back(parse_yaml_scalar(value_part));
        } else {
            break;
        }
    }
    return !out_tokens.empty();
}

int run_setup_ocr(const SetupOcrOptions& opts) {
    std::cout << "SubPipeCLI External PP-OCRv6 Setup\n";
    std::cout << "Detected platform: " << detected_platform_hint() << "\n";
    print_tier_table();

    std::string tier = opts.tier;
    if (tier.empty()) {
        tier = opts.assume_yes ? "small" : prompt_choice("Select model tier (small/medium)", "small");
    }
    if (tier != "small" && tier != "medium") {
        std::cerr << "Invalid tier '" << tier << "'. Expected 'small' or 'medium'.\n";
        return 2;
    }

    std::string mirror = opts.mirror;
    if (mirror.empty()) {
        mirror = opts.assume_yes ? "hf" : prompt_choice("Select download mirror (hf/modelscope)", "hf");
    }
    if (mirror != "hf" && mirror != "modelscope") {
        std::cerr << "Invalid mirror '" << mirror << "'. Expected 'hf' or 'modelscope'.\n";
        return 2;
    }

    const fs::path target_dir = opts.out_dir.empty() ? fs::path(resolve_default_ocr_dir()) : fs::path(opts.out_dir);
    std::error_code ec;
    fs::create_directories(target_dir, ec);
    if (ec) {
        std::cerr << "Cannot create OCR directory: " << target_dir.string() << " (" << ec.message() << ")\n";
        return 2;
    }

    const std::string base = (mirror == "modelscope")
        ? "https://modelscope.cn/models/PaddlePaddle"
        : "https://huggingface.co/PaddlePaddle";
    const std::string det_url = base + "/PP-OCRv6_" + tier + "_det_onnx/resolve/main/inference.onnx";
    const std::string rec_url = base + "/PP-OCRv6_" + tier + "_rec_onnx/resolve/main/inference.onnx";
    const std::string yml_url = base + "/PP-OCRv6_" + tier + "_rec_onnx/resolve/main/inference.yml";
    const std::string dict_url = base + "/PP-OCRv6_" + tier + "_rec_onnx/resolve/main/ppocrv6_dict.txt";

    std::cout << "Target directory: " << target_dir.string() << "\n"
              << "Selected tier:    PP-OCRv6_" << tier << "\n"
              << "Mirror:           " << mirror << "\n";

    bool ok = true;
    std::cout << "[1/3] Downloading det.onnx ...\n";
    ok = ok && download_file(det_url, target_dir / "det.onnx");
    std::cout << "[2/3] Downloading rec.onnx ...\n";
    ok = ok && download_file(rec_url, target_dir / "rec.onnx");
    std::cout << "[3/3] Extracting ppocrv6_dict.txt from inference.yml ...\n";
    if (ok) {
        const fs::path tmp_yml = target_dir / "inference.yml";
        const fs::path dict_path = target_dir / "ppocrv6_dict.txt";
        size_t dict_count = 0;
        bool dict_ok = false;
        if (download_file(yml_url, tmp_yml)) {
            dict_ok = write_dict_from_yaml_file(tmp_yml, dict_path, dict_count);
            std::error_code rm_ec;
            fs::remove(tmp_yml, rm_ec);
            if (dict_ok) {
                std::cout << "      Extracted " << dict_count << " dictionary entries.\n";
            } else {
                std::cerr << "Failed to parse character_dict from inference.yml; falling back to ppocrv6_dict.txt ...\n";
            }
        }
        if (!dict_ok) {
            dict_ok = download_file(dict_url, dict_path);
        }
        ok = ok && dict_ok;
    }

    if (!ok) {
        std::cerr << "\nOne or more downloads failed.\n"
                  << "You can manually place the files in: " << target_dir.string() << "\n"
                  << "  - det.onnx           (PP-OCRv6_" << tier << "_det_onnx/inference.onnx)\n"
                  << "  - rec.onnx           (PP-OCRv6_" << tier << "_rec_onnx/inference.onnx)\n"
                  << "  - ppocrv6_dict.txt   (extracted from PP-OCRv6_" << tier << "_rec_onnx/inference.yml character_dict)\n"
                  << "  - libonnxruntime.dylib / libonnxruntime.so / onnxruntime.dll\n";
        return 1;
    }

    std::cout << "\nModels downloaded. Next, place the matching ONNX Runtime shared library in:\n"
              << "  " << target_dir.string() << "\n"
              << "  (Prefer a GPU-accelerated ONNX Runtime build whenever a supported GPU is available;\n"
              << "   only fall back to the CPU-only build if no GPU is present.)\n"
              << "  - Windows: onnxruntime.dll — prefer DirectML (Microsoft.ML.OnnxRuntime.DirectML, works on\n"
              << "             NVIDIA/AMD/Intel without CUDA) or CUDA; CPU build only as fallback\n"
              << "  - Linux:   libonnxruntime.so — prefer CUDA (onnxruntime-linux-x64-gpu) on NVIDIA GPUs;\n"
              << "             CPU build only as fallback\n"
              << "  - macOS:   libonnxruntime.dylib — prefer CoreML-enabled build (Apple Silicon defaults to\n"
              << "             native Apple Vision and does not require PP-OCRv6)\n\n"
              << "Trying self-test...\n";
    try {
        auto engine = create_ocr_engine(OcrOptions{
            OcrBackendMode::Ppocr, ComputeDevice::Auto, target_dir.string(), {"ja", "en"}, true});
        std::cout << "Self-test OK! Active backend: " << engine->name() << "\n";
    } catch (const std::exception& e) {
        std::cout << "Self-test pending runtime library: " << e.what() << "\n";
    }
    return 0;
}

}  // namespace spc
