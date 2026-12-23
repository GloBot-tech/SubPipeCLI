// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

#include "core/ink_strip.hpp"
#include "core/types.hpp"
#include <optional>
#include <vector>

namespace spc {

struct OcrSample {
    DiffCandidate candidate;
    double pts = 0.0;
    std::vector<TextLine> lines;
    std::vector<uint8_t> anchor_jpeg;
};

std::vector<int> extract_support(
    const InkStrip& strip,
    int frame,
    const std::vector<PixelROI>& boxes,
    int lo,
    int hi
);

double compute_overlap(const InkStrip& strip, const std::vector<int>& ink, int frame);

std::vector<int> extract_gaps(const InkStrip& strip, const std::vector<int>& ink, int anchor);

int trace_edge(
    const InkStrip& strip,
    const std::vector<int>& ink,
    int anchor,
    int step,
    const std::vector<int>& gaps,
    const SegmentationConfig& seg_cfg
);

std::optional<InkTrack> trace_sample(
    const InkStrip& strip,
    const OcrSample& sample,
    const SegmentationConfig& seg_cfg = {}
);

void resolve_conflicts(std::vector<InkTrack>& tracks, const InkStrip& strip);

std::vector<InkTrack> select_tracks(
    const std::vector<InkTrack>& all,
    const InkStrip& strip,
    const SegmentationConfig& seg_cfg = {},
    const InkLimits& limits = {}
);

}  // namespace spc
