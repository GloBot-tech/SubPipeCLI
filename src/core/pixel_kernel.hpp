// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

#include "core/types.hpp"
#include <cstddef>
#include <cstdint>
#include <opencv2/core.hpp>

namespace spc {

struct ChannelRange {
    int lower;
    int upper;
};

struct KdePeakMetrics {
    uint8_t peak_density = 0;
    size_t component_area_pixels = 0;
    double component_area_ratio = 0.0;
    double centroid_x_normalized = 0.0;
    double centroid_y_normalized = 0.0;
};

struct YuvFrameView {
    const uint8_t* y = nullptr;
    int y_stride = 0;
    const uint8_t* uv_or_u = nullptr;
    int uv_or_u_stride = 0;
    const uint8_t* v = nullptr;
    int v_stride = 0;
    int width = 0;
    int height = 0;
    PixelFormat format = PixelFormat::NV12;
    ColorMatrix matrix = ColorMatrix::BT709;
};

// Keeps effective tolerance band width at 2*t+1 near gamut boundaries 0 and 255.
ChannelRange edge_compensated_range(uint8_t target, int tolerance);

// Converts only the requested ROI strip from NV12 or YUV420P to tightly packed BGR (CV_8UC3).
cv::Mat extract_roi_bgr(const YuvFrameView& frame, const PixelROI& roi);

// Computes two LSB-first packed bit planes (foreground ink, contrast-reject mask)
// for a single frame strip. [center_left, center_right) marks the central diff window
// relative to strip coordinates so first-pass morphology remains independent of full width.
bool compute_foreground_strip(
    const YuvFrameView& frame,
    const PixelROI& strip_roi,
    int center_left,
    int center_right,
    RGBColor target,
    int tolerance,
    uint8_t* packed_out,
    size_t capacity_bytes
);

// Binary mask IoU for 0/non-zero byte masks. Returns -1.0 for invalid input or empty union.
double binary_mask_iou(const uint8_t* a, const uint8_t* b, size_t pixel_count);

// Reusable buffer workspace for XOR + Gaussian KDE + 8-connected peak component metrics.
class KdePeakWorkspace {
public:
    KdePeakWorkspace(int width, int height);

    int width() const { return width_; }
    int height() const { return height_; }

    KdePeakMetrics evaluate(
        const uint8_t* reference_mask,
        const uint8_t* current_mask,
        double sigma,
        double component_level_ratio
    );

private:
    int width_;
    int height_;
    cv::Mat difference_;
    cv::Mat density_;
};

}  // namespace spc
