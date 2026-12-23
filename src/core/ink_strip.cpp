// SPDX-License-Identifier: AGPL-3.0-or-later
#include "core/ink_strip.hpp"

#include <algorithm>
#include <stdexcept>

namespace spc {

InkStrip::InkStrip(const DerivedROIs& rois, RGBColor color, int tolerance)
    : rois_(rois),
      color_(color),
      tolerance_(tolerance),
      strip_x_(std::min(rois.diff_roi.x1, rois.ocr_roi.x1)),
      width_(std::max(rois.diff_roi.x2, rois.ocr_roi.x2) - strip_x_),
      height_(rois.diff_roi.height()),
      plane_bytes_((static_cast<size_t>(width_) * static_cast<size_t>(height_) + 7) / 8) {
    if (width_ <= 0 || height_ <= 0) {
        throw std::invalid_argument("InkStrip requires positive strip dimensions");
    }
}

void InkStrip::append_frame(const YuvFrameView& yuv, double start_sec, double end_sec) {
    std::vector<uint8_t> bits(plane_bytes_ * 2, 0);
    const PixelROI strip_roi{strip_x_, rois_.diff_roi.y1, strip_x_ + width_, rois_.diff_roi.y2};
    const int center_left = rois_.diff_roi.x1 - strip_x_;
    const int center_right = rois_.diff_roi.x2 - strip_x_;
    const bool ok = compute_foreground_strip(
        yuv, strip_roi, center_left, center_right,
        color_, tolerance_, bits.data(), bits.size());
    if (!ok) {
        throw std::runtime_error("Failed to compute foreground strip for frame");
    }
    frames_.push_back(std::move(bits));
    times_.push_back(start_sec);
    ends_.push_back(end_sec);
}

void InkStrip::append_packed(std::vector<uint8_t> packed, double start_sec, double end_sec) {
    if (packed.size() != plane_bytes_ && packed.size() != plane_bytes_ * 2) {
        throw std::invalid_argument("Packed strip buffer has unexpected size");
    }
    frames_.push_back(std::move(packed));
    times_.push_back(start_sec);
    ends_.push_back(end_sec);
}

uint8_t InkStrip::vote_byte(uint8_t a, uint8_t b, uint8_t c, uint8_t d, uint8_t e) {
    const uint8_t pair = static_cast<uint8_t>((a & b) | (c & d));
    return static_cast<uint8_t>(
        (a & b & (c | d)) |
        (c & d & (a | b)) |
        (e & (pair | ((a | b) & (c | d))))
    );
}

std::pair<std::vector<uint8_t>, int> InkStrip::voted_mask(size_t index) const {
    const PixelROI& roi = rois_.diff_roi;
    const int left = roi.x1 - strip_x_;
    const size_t n = frames_.size();

    std::vector<uint8_t> voted(frames_[index].begin(), frames_[index].begin() + plane_bytes_);
    if (n > 0) {
        const auto& a = frames_[index >= 2 ? index - 2 : 0];
        const auto& b = frames_[index >= 1 ? index - 1 : 0];
        const auto& c = frames_[index];
        const auto& d = frames_[std::min(n - 1, index + 1)];
        const auto& e = frames_[std::min(n - 1, index + 2)];
        const int dw = roi.width();
        for (int row = 0; row < height_; ++row) {
            const size_t start = static_cast<size_t>(row) * width_ + left;
            const size_t j_begin = start / 8;
            const size_t j_end = (start + dw - 1) / 8;
            for (size_t j = j_begin; j <= j_end; ++j) {
                voted[j] = vote_byte(a[j], b[j], c[j], d[j], e[j]);
            }
        }
    }

    const int dw = roi.width();
    std::vector<uint8_t> mask(static_cast<size_t>(dw) * height_, 0);
    int count = 0;
    for (int row = 0; row < height_; ++row) {
        for (int col = 0; col < dw; ++col) {
            const size_t p = static_cast<size_t>(row) * width_ + left + col;
            if ((voted[p >> 3] & (1u << (p & 7))) != 0) {
                mask[static_cast<size_t>(row) * dw + col] = 255;
                ++count;
            }
        }
    }
    return {std::move(mask), count};
}

size_t InkStrip::nearest(double t) const {
    if (times_.empty()) return 0;
    auto it = std::lower_bound(times_.begin(), times_.end(), t);
    size_t lo = static_cast<size_t>(it - times_.begin());
    if (lo > 0 && (lo == times_.size() || t - times_[lo - 1] < times_[lo] - t)) {
        return lo - 1;
    }
    return std::min(lo, times_.size() - 1);
}

}  // namespace spc
