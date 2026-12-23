// SPDX-License-Identifier: AGPL-3.0-or-later
#include "core/ink_read.hpp"

#include <algorithm>
#include <cmath>
#include <opencv2/imgproc.hpp>
#include <vector>

namespace spc {

cv::Mat InkView::retry_image() const {
    if (image.empty()) return {};
    cv::Mat upscaled;
    cv::resize(image, upscaled, cv::Size(image.cols * 2, image.rows * 2), 0, 0, cv::INTER_CUBIC);
    cv::Mat inverted;
    cv::bitwise_not(upscaled, inverted);
    return inverted;
}

std::optional<InkView> build_aligned_image(const InkStrip& strip, const InkTrack& track) {
    const int n = std::min(23, track.end - track.start);
    if (n <= 1) return std::nullopt;

    const int w = strip.width();
    const int h = strip.height();
    std::vector<uint8_t> votes(static_cast<size_t>(w) * h, 0);
    for (int j = 0; j < n; ++j) {
        const size_t idx = static_cast<size_t>(track.start + j * (track.end - track.start - 1) / (n - 1));
        const auto& bits = strip.frame(idx);
        for (size_t p = 0; p < votes.size(); ++p) {
            if ((bits[p >> 3] & (1u << (p & 7))) != 0) {
                ++votes[p];
            }
        }
    }

    const uint8_t threshold = static_cast<uint8_t>(std::max(2, (n + 2) / 3));
    std::vector<int> cols(static_cast<size_t>(w), 0);
    for (size_t p = 0; p < votes.size(); ++p) {
        if (votes[p] >= threshold) {
            ++cols[p % static_cast<size_t>(w)];
        }
    }

    const int axis = strip.rois().diff_roi.x1 - strip.strip_x() + strip.rois().diff_roi.width() / 2;
    const int min_col_hits = std::max(2, h / 22);
    auto find_limit = [&](int dir) {
        int last = axis;
        int i = axis;
        while (i >= 0 && i < w && std::abs(i - last) <= h) {
            if (cols[static_cast<size_t>(i)] >= min_col_hits) {
                last = i;
            }
            i += dir;
        }
        return last;
    };

    const int left = std::max(0, find_limit(-1) - 2);
    const int right = std::min(w, find_limit(1) + 3);
    if (right - left <= h / 3) return std::nullopt;

    const int pad = h / 2;
    const int out_w = (right - left) + 2 * pad;
    const int out_h = h + 2 * pad;
    cv::Mat img(out_h, out_w, CV_8UC1, cv::Scalar(255));

    int area = 0;
    int crossings = 0;
    int boundary = 0;
    for (int row = 0; row < h; ++row) {
        uint8_t* dst = img.ptr<uint8_t>(row + pad) + pad;
        for (int col = left; col < right; ++col) {
            const size_t p = static_cast<size_t>(row) * w + col;
            const int v = votes[p];
            dst[col - left] = static_cast<uint8_t>(std::max(0, 255 - v * 480 / n));
            if (v < threshold) continue;
            ++area;
            if (row == 0 || row == h - 1) ++boundary;
            if (col == left || votes[p - 1] < threshold) ++crossings;
            if (row == 0 || votes[p - w] < threshold) ++crossings;
        }
    }
    if (area <= 0) return std::nullopt;

    InkView view;
    view.image = std::move(img);
    view.thickness = static_cast<double>(area) / static_cast<double>(std::max(1, crossings) * h);
    view.span = static_cast<double>(right - left) / static_cast<double>(h);
    view.boundary_load = static_cast<double>(boundary * h) / static_cast<double>(area * 2);
    return view;
}

}  // namespace spc
