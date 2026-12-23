// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

#include "core/pixel_kernel.hpp"
#include "core/types.hpp"
#include <cstddef>
#include <cstdint>
#include <utility>
#include <vector>

namespace spc {

// Stores per-frame packed foreground and contrast-reject bit planes across the union
// of diffROI and ocrROI. Only the central diffROI is voted during first-pass splitting.
class InkStrip {
public:
    InkStrip(const DerivedROIs& rois, RGBColor color, int tolerance);

    size_t plane_bytes() const { return plane_bytes_; }
    size_t frame_count() const { return frames_.size(); }
    int strip_x() const { return strip_x_; }
    int width() const { return width_; }
    int height() const { return height_; }
    const DerivedROIs& rois() const { return rois_; }
    RGBColor color() const { return color_; }
    int tolerance() const { return tolerance_; }

    const std::vector<uint8_t>& frame(size_t i) const { return frames_[i]; }
    double time(size_t i) const { return times_[i]; }
    double end(size_t i) const { return ends_[i]; }
    const std::vector<double>& times() const { return times_; }
    const std::vector<double>& ends() const { return ends_; }

    void append_frame(const YuvFrameView& yuv, double start_sec, double end_sec);
    void append_packed(std::vector<uint8_t> packed, double start_sec, double end_sec);

    // 5-frame majority vote over central diffROI bytes. Returns (0/255 mask, matched_pixels).
    std::pair<std::vector<uint8_t>, int> voted_mask(size_t index) const;

    // Nearest frame index to timestamp t (seconds).
    size_t nearest(double t) const;

    static uint8_t vote_byte(uint8_t a, uint8_t b, uint8_t c, uint8_t d, uint8_t e);

private:
    DerivedROIs rois_;
    RGBColor color_;
    int tolerance_;
    int strip_x_;
    int width_;
    int height_;
    size_t plane_bytes_;
    std::vector<std::vector<uint8_t>> frames_;
    std::vector<double> times_;
    std::vector<double> ends_;
};

}  // namespace spc
