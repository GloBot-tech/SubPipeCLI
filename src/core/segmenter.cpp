// SPDX-License-Identifier: AGPL-3.0-or-later
#include "core/segmenter.hpp"

#include <algorithm>

namespace spc {

Segmenter::Segmenter(int mask_width, const SegmentationConfig& config)
    : mask_width_(mask_width), config_(config) {}

void Segmenter::emit(const ActiveSegment& seg, std::vector<DiffCandidate>& out_candidates) {
    const double duration = seg.end_sec - seg.start_sec;
    if (duration + 1e-6 >= config_.min_segment_sec) {
        out_candidates.push_back(DiffCandidate{
            next_index_++,
            seg.start_sec,
            seg.end_sec,
            seg.representative_pts,
            seg.representative_matched_pixels,
            seg.uses_inverted_mask
        });
    }
}

bool Segmenter::should_split(
    const std::vector<uint8_t>& ref_mask,
    const std::vector<uint8_t>& cur_mask,
    double ref_iou
) {
    if (ref_iou >= config_.stable_iou) return false;
    if (ref_iou < config_.forced_split_iou) return true;
    const int height = static_cast<int>(cur_mask.size()) / mask_width_;
    if (!kde_ || kde_->width() != mask_width_ || kde_->height() != height) {
        kde_ = std::make_unique<KdePeakWorkspace>(mask_width_, height);
    }
    const KdePeakMetrics m = kde_->evaluate(
        ref_mask.data(), cur_mask.data(),
        config_.gaussian_sigma, config_.peak_component_level_ratio);
    const double edge_px = std::min({
        m.centroid_x_normalized * static_cast<double>(mask_width_ - 1),
        (1.0 - m.centroid_x_normalized) * static_cast<double>(mask_width_ - 1),
        m.centroid_y_normalized * static_cast<double>(height - 1),
        (1.0 - m.centroid_y_normalized) * static_cast<double>(height - 1)
    });
    const double area_per_sq = static_cast<double>(m.component_area_pixels) /
                               static_cast<double>(height * height);
    const double edge_glyphs = edge_px / static_cast<double>(height);
    return m.peak_density >= config_.absolute_peak_density_minimum &&
           area_per_sq >= config_.min_peak_area_per_glyph_sq &&
           edge_glyphs >= config_.min_peak_edge_distance_glyph_heights;
}

void Segmenter::consume(
    double pts_sec,
    double end_sec,
    int matched_pixels,
    const std::vector<uint8_t>& mask,
    std::vector<DiffCandidate>& out_candidates
) {
    if (matched_pixels < config_.minimum_matched_pixels) {
        if (!active_) return;
        active_->misses += 1;
        if (active_->misses > config_.gap_tolerance_frames) {
            emit(*active_, out_candidates);
            active_.reset();
        }
        return;
    }

    auto start_segment = [&]() -> ActiveSegment {
        const double coverage = static_cast<double>(matched_pixels) /
                                static_cast<double>(mask.size());
        const bool inverted = coverage >= config_.invert_mask_coverage_at_least;
        std::vector<uint8_t> init_mask = mask;
        if (inverted) {
            for (uint8_t& px : init_mask) px = static_cast<uint8_t>(255u - px);
        }
        return ActiveSegment{pts_sec, end_sec, pts_sec, matched_pixels, std::move(init_mask), inverted, 0};
    };

    if (!active_) {
        active_ = start_segment();
        return;
    }

    std::vector<uint8_t> comparison;
    const std::vector<uint8_t>* cmp_ptr = &mask;
    if (active_->uses_inverted_mask) {
        comparison.resize(mask.size());
        for (size_t i = 0; i < mask.size(); ++i) {
            comparison[i] = static_cast<uint8_t>(255u - mask[i]);
        }
        cmp_ptr = &comparison;
    }

    const double raw_iou = binary_mask_iou(cmp_ptr->data(), active_->reference_mask.data(), cmp_ptr->size());
    const double iou = raw_iou >= 0.0 ? raw_iou : 0.0;
    if (should_split(active_->reference_mask, *cmp_ptr, iou)) {
        emit(*active_, out_candidates);
        active_ = start_segment();
        return;
    }

    active_->end_sec = end_sec;
    active_->misses = 0;
    if (matched_pixels > active_->representative_matched_pixels) {
        active_->representative_pts = pts_sec;
        active_->representative_matched_pixels = matched_pixels;
    }
}

void Segmenter::finish(std::vector<DiffCandidate>& out_candidates) {
    if (active_) {
        emit(*active_, out_candidates);
        active_.reset();
    }
}

std::vector<DiffCandidate> split_strip_candidates(
    const InkStrip& strip,
    const SegmentationConfig& config
) {
    Segmenter seg(strip.rois().diff_roi.width(), config);
    std::vector<DiffCandidate> candidates;
    for (size_t i = 0; i < strip.frame_count(); ++i) {
        auto [mask, count] = strip.voted_mask(i);
        seg.consume(strip.time(i), strip.end(i), count, mask, candidates);
    }
    seg.finish(candidates);
    return candidates;
}

}  // namespace spc
