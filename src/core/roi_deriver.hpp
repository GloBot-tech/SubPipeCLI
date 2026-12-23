// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

#include "core/types.hpp"
#include <string>

namespace spc {

PixelROI parse_roi(const std::string& raw);

// Derives a resolution-adaptive centered diff monitoring band and full-width OCR band
// from a single representative tight subtitle bounding box.
DerivedROIs derive_rois(const PixelROI& tight_roi, int frame_width, int frame_height);

}  // namespace spc
