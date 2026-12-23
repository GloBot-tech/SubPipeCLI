// SPDX-License-Identifier: AGPL-3.0-or-later
#include "core/pixel_kernel.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <opencv2/imgproc.hpp>
#include <stdexcept>
#include <vector>

namespace spc {
namespace {

inline uint8_t clamp_u8(int value) {
    return static_cast<uint8_t>(std::clamp(value, 0, 255));
}

bool valid_yuv_geometry(const YuvFrameView& f, const PixelROI& roi) {
    if (!f.y || !f.uv_or_u || f.width < 2 || f.height < 2) return false;
    if ((f.width % 2) != 0 || (f.height % 2) != 0) return false;
    if (f.y_stride < f.width) return false;
    if (f.format == PixelFormat::NV12) {
        if (f.uv_or_u_stride < f.width) return false;
    } else {
        if (!f.v || f.uv_or_u_stride < f.width / 2 || f.v_stride < f.width / 2) return false;
    }
    return roi.x1 >= 0 && roi.y1 >= 0 && roi.x2 > roi.x1 && roi.y2 > roi.y1 &&
           roi.x2 <= f.width && roi.y2 <= f.height;
}

cv::Rect aligned_420_roi(const PixelROI& roi) {
    const int ax1 = roi.x1 & ~1;
    const int ay1 = roi.y1 & ~1;
    const int ax2 = (roi.x2 + 1) & ~1;
    const int ay2 = (roi.y2 + 1) & ~1;
    return cv::Rect(ax1, ay1, ax2 - ax1, ay2 - ay1);
}

cv::Mat bgr_from_420_roi(const YuvFrameView& f, const cv::Rect& aligned) {
    cv::Mat bgr(aligned.height, aligned.width, CV_8UC3);
    // Video-range Y'CbCr -> BGR using 14-bit fixed-point arithmetic.
    constexpr int cy = 19077;
    const int crv = (f.matrix == ColorMatrix::BT709) ? 29372 : 26149;
    const int cgu = (f.matrix == ColorMatrix::BT709) ? -3494 : -6419;
    const int cgv = (f.matrix == ColorMatrix::BT709) ? -8731 : -13320;
    const int cbu = (f.matrix == ColorMatrix::BT709) ? 34610 : 33050;

    for (int ry = 0; ry < aligned.height; ++ry) {
        const int src_y = aligned.y + ry;
        const uint8_t* y_row = f.y + static_cast<size_t>(src_y) * f.y_stride;
        uint8_t* dst = bgr.ptr<uint8_t>(ry);

        if (f.format == PixelFormat::NV12) {
            const uint8_t* uv_row = f.uv_or_u + static_cast<size_t>(src_y / 2) * f.uv_or_u_stride;
            for (int rx = 0; rx < aligned.width; ++rx) {
                const int src_x = aligned.x + rx;
                const int uv_idx = src_x & ~1;
                const int c = (static_cast<int>(y_row[src_x]) - 16) * cy;
                const int d = static_cast<int>(uv_row[uv_idx]) - 128;
                const int e = static_cast<int>(uv_row[uv_idx + 1]) - 128;
                dst[rx * 3 + 0] = clamp_u8((c + cbu * d + 8192) >> 14);
                dst[rx * 3 + 1] = clamp_u8((c + cgu * d + cgv * e + 8192) >> 14);
                dst[rx * 3 + 2] = clamp_u8((c + crv * e + 8192) >> 14);
            }
        } else {
            const uint8_t* u_row = f.uv_or_u + static_cast<size_t>(src_y / 2) * f.uv_or_u_stride;
            const uint8_t* v_row = f.v + static_cast<size_t>(src_y / 2) * f.v_stride;
            for (int rx = 0; rx < aligned.width; ++rx) {
                const int src_x = aligned.x + rx;
                const int uv_idx = src_x >> 1;
                const int c = (static_cast<int>(y_row[src_x]) - 16) * cy;
                const int d = static_cast<int>(u_row[uv_idx]) - 128;
                const int e = static_cast<int>(v_row[uv_idx]) - 128;
                dst[rx * 3 + 0] = clamp_u8((c + cbu * d + 8192) >> 14);
                dst[rx * 3 + 1] = clamp_u8((c + cgu * d + cgv * e + 8192) >> 14);
                dst[rx * 3 + 2] = clamp_u8((c + crv * e + 8192) >> 14);
            }
        }
    }
    return bgr;
}

}  // namespace

ChannelRange edge_compensated_range(uint8_t target, int tolerance) {
    int lower = std::max(0, static_cast<int>(target) - tolerance);
    int upper = std::min(255, static_cast<int>(target) + tolerance);
    const int desired = std::min(256, 2 * tolerance + 1);
    const int missing = desired - (upper - lower + 1);
    if (missing > 0 && lower == 0 && upper < 255) {
        upper = std::min(255, upper + missing);
    } else if (missing > 0 && upper == 255 && lower > 0) {
        lower = std::max(0, lower - missing);
    }
    return {lower, upper};
}

cv::Mat extract_roi_bgr(const YuvFrameView& frame, const PixelROI& roi) {
    if (!valid_yuv_geometry(frame, roi)) {
        throw std::invalid_argument("Invalid YUV frame or ROI geometry");
    }
    const cv::Rect aligned = aligned_420_roi(roi);
    const cv::Mat full_bgr = bgr_from_420_roi(frame, aligned);
    return full_bgr(cv::Rect(roi.x1 - aligned.x, roi.y1 - aligned.y, roi.width(), roi.height())).clone();
}

bool compute_foreground_strip(
    const YuvFrameView& frame,
    const PixelROI& strip_roi,
    int center_left,
    int center_right,
    RGBColor target,
    int tolerance,
    uint8_t* packed_out,
    size_t capacity_bytes
) {
    if (!valid_yuv_geometry(frame, strip_roi) || tolerance < 0 || tolerance > 255 || !packed_out) {
        return false;
    }
    const int sw = strip_roi.width();
    const int sh = strip_roi.height();
    if (center_left < 0 || center_right <= center_left || center_right > sw) {
        return false;
    }
    const size_t plane_bytes = (static_cast<size_t>(sw) * static_cast<size_t>(sh) + 7) / 8;
    if (capacity_bytes < plane_bytes * 2) {
        return false;
    }

    const cv::Rect aligned = aligned_420_roi(strip_roi);
    const cv::Mat bgr = bgr_from_420_roi(frame, aligned);
    cv::Mat strip = bgr(cv::Rect(strip_roi.x1 - aligned.x, strip_roi.y1 - aligned.y, sw, sh));

    const int radius = std::max(2, static_cast<int>(std::round(0.12 * strip.rows)));
    const cv::Mat kernel = cv::getStructuringElement(cv::MORPH_RECT, {2 * radius + 1, 2 * radius + 1});
    const cv::Scalar target_bgr(target.b, target.g, target.r);
    cv::Mat rejected(strip.size(), CV_8UC1, cv::Scalar(0));

    auto extract_foreground = [&](const cv::Mat& pixels, bool is_center) -> cv::Mat {
        auto range_mask = [&](int t) {
            const auto br = edge_compensated_range(target.b, t);
            const auto gr = edge_compensated_range(target.g, t);
            const auto rr = edge_compensated_range(target.r, t);
            cv::Mat result;
            cv::inRange(pixels, cv::Scalar(br.lower, gr.lower, rr.lower),
                        cv::Scalar(br.upper, gr.upper, rr.upper), result);
            return result;
        };

        cv::Mat diff, channels[3], contrast;
        cv::Mat mask = range_mask(std::max(0, tolerance - 6));
        cv::absdiff(pixels, target_bgr, diff);
        cv::split(diff, channels);
        cv::max(channels[0], channels[1], diff);
        cv::max(diff, channels[2], diff);
        cv::morphologyEx(diff, contrast, cv::MORPH_BLACKHAT, kernel);

        cv::dilate(mask, mask, cv::Mat());
        mask &= range_mask(std::min(255, tolerance + 6));

        cv::Mat lost = mask & (contrast < 24);
        if (is_center) {
            lost.copyTo(rejected.colRange(center_left, center_right));
        } else {
            rejected = lost;
        }
        mask &= (contrast >= 24);
        return mask;
    };

    cv::Mat full = extract_foreground(strip, false);
    if (center_left != 0 || center_right != strip.cols) {
        extract_foreground(strip.colRange(center_left, center_right), true)
            .copyTo(full.colRange(center_left, center_right));
    }

    const size_t total = full.total();
    std::memset(packed_out, 0, plane_bytes * 2);
    uint8_t* rej_dst = packed_out + plane_bytes;
    for (size_t i = 0; i < total; ++i) {
        if (full.data[i]) {
            packed_out[i >> 3] |= static_cast<uint8_t>(1u << (i & 7));
        }
        if (rejected.data[i]) {
            rej_dst[i >> 3] |= static_cast<uint8_t>(1u << (i & 7));
        }
    }
    return true;
}

double binary_mask_iou(const uint8_t* a, const uint8_t* b, size_t pixel_count) {
    if (!a || !b || pixel_count == 0) return -1.0;
    size_t inter = 0;
    size_t uni = 0;
    for (size_t i = 0; i < pixel_count; ++i) {
        const bool va = a[i] != 0;
        const bool vb = b[i] != 0;
        inter += (va && vb) ? 1 : 0;
        uni += (va || vb) ? 1 : 0;
    }
    return uni == 0 ? -1.0 : static_cast<double>(inter) / static_cast<double>(uni);
}

KdePeakWorkspace::KdePeakWorkspace(int width, int height)
    : width_(width), height_(height) {
    if (width < 1 || height < 1) {
        throw std::invalid_argument("KdePeakWorkspace requires positive dimensions");
    }
    difference_.create(height, width, CV_8UC1);
    density_.create(height, width, CV_8UC1);
}

KdePeakMetrics KdePeakWorkspace::evaluate(
    const uint8_t* reference_mask,
    const uint8_t* current_mask,
    double sigma,
    double component_level_ratio
) {
    KdePeakMetrics out;
    if (!reference_mask || !current_mask || sigma <= 0.0 ||
        component_level_ratio <= 0.0 || component_level_ratio > 1.0 ||
        !std::isfinite(component_level_ratio)) {
        return out;
    }
    const cv::Mat ref(height_, width_, CV_8UC1, const_cast<uint8_t*>(reference_mask));
    const cv::Mat cur(height_, width_, CV_8UC1, const_cast<uint8_t*>(current_mask));
    cv::bitwise_xor(ref, cur, difference_);
    cv::GaussianBlur(difference_, density_, cv::Size(), sigma, sigma, cv::BORDER_REPLICATE);

    int peak_x = 0;
    int peak_y = 0;
    uint8_t peak = 0;
    for (int y = 0; y < height_; ++y) {
        const uint8_t* row = density_.ptr<uint8_t>(y);
        for (int x = 0; x < width_; ++x) {
            if (row[x] > peak) {
                peak = row[x];
                peak_x = x;
                peak_y = y;
            }
        }
    }
    out.peak_density = peak;
    if (peak == 0) return out;

    const double minimum = static_cast<double>(peak) * component_level_ratio;
    std::vector<uint8_t> seen(static_cast<size_t>(width_) * height_, 0);
    std::vector<int> stack;
    stack.reserve(static_cast<size_t>(width_) * height_ / 4);
    const int start_idx = peak_y * width_ + peak_x;
    stack.push_back(start_idx);
    seen[start_idx] = 1;

    double mass = 0.0;
    double weighted_x = 0.0;
    double weighted_y = 0.0;
    while (!stack.empty()) {
        const int idx = stack.back();
        stack.pop_back();
        const int x = idx % width_;
        const int y = idx / width_;
        const double val = density_.ptr<uint8_t>(y)[x];
        ++out.component_area_pixels;
        mass += val;
        weighted_x += static_cast<double>(x) * val;
        weighted_y += static_cast<double>(y) * val;

        for (int dy = -1; dy <= 1; ++dy) {
            for (int dx = -1; dx <= 1; ++dx) {
                if (dx == 0 && dy == 0) continue;
                const int nx = x + dx;
                const int ny = y + dy;
                if (nx < 0 || nx >= width_ || ny < 0 || ny >= height_) continue;
                const int nidx = ny * width_ + nx;
                if (seen[nidx] || density_.ptr<uint8_t>(ny)[nx] < minimum) continue;
                seen[nidx] = 1;
                stack.push_back(nidx);
            }
        }
    }
    out.component_area_ratio = static_cast<double>(out.component_area_pixels) /
                               static_cast<double>(width_ * height_);
    if (mass > 0.0) {
        out.centroid_x_normalized = weighted_x / mass / std::max(1, width_ - 1);
        out.centroid_y_normalized = weighted_y / mass / std::max(1, height_ - 1);
    }
    return out;
}

}  // namespace spc
