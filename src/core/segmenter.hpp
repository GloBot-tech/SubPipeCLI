// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

#include "core/ink_strip.hpp"
#include "core/pixel_kernel.hpp"
#include "core/types.hpp"
#include <memory>
#include <optional>
#include <vector>

namespace spc {

class Segmenter {
public:
    Segmenter(int mask_width, const SegmentationConfig& config = {});

    void consume(
        double pts_sec,
        double end_sec,
        int matched_pixels,
        const std::vector<uint8_t>& mask,
        std::vector<DiffCandidate>& out_candidates
    );

    void finish(std::vector<DiffCandidate>& out_candidates);

private:
    struct ActiveSegment {
        double start_sec = 0.0;
        double end_sec = 0.0;
        double representative_pts = 0.0;
        int representative_matched_pixels = 0;
        std::vector<uint8_t> reference_mask;
        bool uses_inverted_mask = false;
        int misses = 0;
    };

    void emit(const ActiveSegment& seg, std::vector<DiffCandidate>& out_candidates);
    bool should_split(const std::vector<uint8_t>& ref_mask,
                      const std::vector<uint8_t>& cur_mask,
                      double ref_iou);

    int mask_width_;
    SegmentationConfig config_;
    int next_index_ = 0;
    std::optional<ActiveSegment> active_;
    std::unique_ptr<KdePeakWorkspace> kde_;
};

// Runs first-pass voted segmentation over an InkStrip and returns candidate spans.
std::vector<DiffCandidate> split_strip_candidates(
    const InkStrip& strip,
    const SegmentationConfig& config = {}
);

}  // namespace spc
