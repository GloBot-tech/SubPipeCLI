// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

#include <cstdint>
#include <utility>
#include <vector>

namespace spc {

// Composes a vertically stacked JPEG reference sheet entirely in memory.
// Draws pure ASCII badges ([#01]..[#NN]) on the left margin without rendering
// draft OCR text onto the image (prevents visual anchoring bias).
std::vector<uint8_t> compose_reference_sheet_jpeg(
    const std::vector<std::pair<int, std::vector<uint8_t>>>& numbered_crops,
    int tile_width = 1200,
    int jpeg_quality = 88
);

}  // namespace spc
