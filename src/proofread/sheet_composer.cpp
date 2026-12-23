// SPDX-License-Identifier: AGPL-3.0-or-later
#include "proofread/sheet_composer.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <opencv2/imgcodecs.hpp>
#include <opencv2/imgproc.hpp>
#include <stdexcept>

namespace spc {

std::vector<uint8_t> compose_reference_sheet_jpeg(
    const std::vector<std::pair<int, std::vector<uint8_t>>>& numbered_crops,
    int tile_width,
    int jpeg_quality
) {
    if (numbered_crops.empty()) return {};

    constexpr int kBadgeWidth = 86;
    constexpr int kGap = 6;
    const int img_width = std::max(128, tile_width - kBadgeWidth);

    std::vector<cv::Mat> decoded;
    decoded.reserve(numbered_crops.size());
    std::vector<int> row_heights;
    row_heights.reserve(numbered_crops.size());

    int total_h = kGap;
    for (const auto& [badge_id, bytes] : numbered_crops) {
        (void)badge_id;
        cv::Mat raw = cv::imdecode(bytes, cv::IMREAD_COLOR);
        if (raw.empty()) {
            throw std::runtime_error("Failed to decode in-memory anchor crop for reference sheet");
        }
        const int scaled_h = std::max(28, static_cast<int>(std::lround(
            static_cast<double>(raw.rows) * static_cast<double>(img_width) / std::max(1, raw.cols))));
        cv::Mat resized;
        cv::resize(raw, resized, cv::Size(img_width, scaled_h), 0, 0, cv::INTER_AREA);
        decoded.push_back(std::move(resized));
        row_heights.push_back(scaled_h);
        total_h += scaled_h + kGap;
    }

    cv::Mat canvas(total_h, kBadgeWidth + img_width, CV_8UC3, cv::Scalar(20, 22, 26));
    int y = kGap;
    for (size_t i = 0; i < decoded.size(); ++i) {
        const int rh = row_heights[i];
        cv::rectangle(canvas, cv::Rect(0, y, kBadgeWidth - 2, rh), cv::Scalar(38, 42, 50), cv::FILLED);
        char label[16];
        std::snprintf(label, sizeof(label), "[#%02d]", numbered_crops[i].first);
        cv::putText(
            canvas, label, cv::Point(8, y + rh / 2 + 6),
            cv::FONT_HERSHEY_SIMPLEX, 0.58, cv::Scalar(100, 235, 255), 2, cv::LINE_AA);
        decoded[i].copyTo(canvas(cv::Rect(kBadgeWidth, y, img_width, rh)));
        y += rh + kGap;
    }

    std::vector<uint8_t> out_jpeg;
    std::vector<int> params = {cv::IMWRITE_JPEG_QUALITY, std::clamp(jpeg_quality, 50, 98)};
    if (!cv::imencode(".jpg", canvas, out_jpeg, params)) {
        throw std::runtime_error("Failed to encode reference sheet JPEG");
    }
    return out_jpeg;
}

}  // namespace spc
