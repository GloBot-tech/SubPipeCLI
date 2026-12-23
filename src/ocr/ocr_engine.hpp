// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

#include "core/types.hpp"
#include <memory>
#include <opencv2/core.hpp>
#include <string>
#include <vector>

namespace spc {

enum class OcrBackendMode {
    Auto,
    Vision,
    Ppocr
};

enum class ComputeDevice {
    Auto,
    Gpu,
    Cpu
};

struct OcrOptions {
    OcrBackendMode backend = OcrBackendMode::Auto;
    ComputeDevice device = ComputeDevice::Auto;
    std::string ocr_dir;  // optional explicit directory for externally linked PP-OCRv6
    std::vector<std::string> languages;  // required, priority-ordered language codes
    bool auto_detect_language = true;    // enabled by default on backends that support it
};

class OcrEngine {
public:
    virtual ~OcrEngine() = default;

    // Human-readable name (e.g. "apple_vision", "ppocr_v6:coreml", "ppocr_v6:cpu").
    virtual std::string name() const = 0;

    // Detects and recognizes text lines inside a BGR crop (CV_8UC3), returning
    // line ROIs and per-character boxes mapped to [0..target_w, 0..target_h].
    virtual std::vector<TextLine> locate(
        const cv::Mat& bgr_crop,
        int target_width,
        int target_height
    ) = 0;

    // Recognizes a pre-cropped single-line image (CV_8UC1 or CV_8UC3), skipping detection.
    virtual std::string recognize_line(const cv::Mat& image) = 0;
};

std::unique_ptr<OcrEngine> create_ocr_engine(const OcrOptions& options);

// Resolves the directory searched for externally linked PP-OCRv6 runtime & weights.
std::string resolve_default_ocr_dir();

}  // namespace spc
