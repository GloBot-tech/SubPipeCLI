// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

#include "core/ink_strip.hpp"
#include "core/types.hpp"
#include <opencv2/core.hpp>
#include <optional>

namespace spc {

struct InkView {
    cv::Mat image;        // CV_8UC1 dark ink on white background with padding
    double thickness = 0.0;
    double span = 0.0;
    double boundary_load = 0.0;

    // 2x upscaled color-inverted retry image for thin/difficult glyphs.
    cv::Mat retry_image() const;
};

std::optional<InkView> build_aligned_image(const InkStrip& strip, const InkTrack& track);

}  // namespace spc
