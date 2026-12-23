// SPDX-License-Identifier: AGPL-3.0-or-later
#include "ocr/setup_ocr.hpp"
#include "ocr/ocr_engine.hpp"

#include <curl/curl.h>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>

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
    const std::string dict_url = base + "/PP-OCRv6_" + tier + "_rec_onnx/resolve/main/ppocrv6_dict.txt";

    std::cout << "Target directory: " << target_dir.string() << "\n"
              << "Selected tier:    PP-OCRv6_" << tier << "\n"
              << "Mirror:           " << mirror << "\n";

    bool ok = true;
    std::cout << "[1/3] Downloading det.onnx ...\n";
    ok = ok && download_file(det_url, target_dir / "det.onnx");
    std::cout << "[2/3] Downloading rec.onnx ...\n";
    ok = ok && download_file(rec_url, target_dir / "rec.onnx");
    std::cout << "[3/3] Downloading ppocrv6_dict.txt ...\n";
    ok = ok && download_file(dict_url, target_dir / "ppocrv6_dict.txt");

    if (!ok) {
        std::cerr << "\nOne or more downloads failed.\n"
                  << "You can manually place the files in: " << target_dir.string() << "\n"
                  << "  - det.onnx           (PP-OCRv6_" << tier << "_det_onnx)\n"
                  << "  - rec.onnx           (PP-OCRv6_" << tier << "_rec_onnx)\n"
                  << "  - ppocrv6_dict.txt   (matching vocabulary dictionary)\n"
                  << "  - libonnxruntime.dylib / libonnxruntime.so / onnxruntime.dll\n";
        return 1;
    }

    std::cout << "\nModels downloaded. Next, place the matching ONNX Runtime shared library in:\n"
              << "  " << target_dir.string() << "\n"
              << "  - Windows: onnxruntime.dll (DirectML or CUDA NuGet / GitHub release)\n"
              << "  - Linux:   libonnxruntime.so (CPU or CUDA release)\n"
              << "  - macOS:   libonnxruntime.dylib (Homebrew or GitHub release)\n\n"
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
