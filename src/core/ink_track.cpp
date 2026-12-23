// SPDX-License-Identifier: AGPL-3.0-or-later
#include "core/ink_track.hpp"
#include "core/ink_read.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <set>

namespace spc {

std::vector<int> extract_support(
    const InkStrip& strip,
    int frame,
    const std::vector<PixelROI>& boxes,
    int lo,
    int hi
) {
    const int interval = std::max(1, std::min(4, (hi - lo) / 3));
    const auto& a = strip.frame(static_cast<size_t>(std::max(lo, frame - interval)));
    const auto& b = strip.frame(static_cast<size_t>(frame));
    const auto& c = strip.frame(static_cast<size_t>(std::min(hi - 1, frame + interval)));

    const int h = strip.height();
    const int w = strip.width();
    const int sx = strip.strip_x();
    const int dy1 = strip.rois().diff_roi.y1;

    std::set<PixelROI> unique_boxes(boxes.begin(), boxes.end());
    std::vector<int> ink;
    for (const PixelROI& box : unique_boxes) {
        const int top = std::max(0, box.y1 - dy1);
        const int bottom = std::min(h, box.y2 - dy1);
        const int left = std::max(0, box.x1 - sx);
        const int right = std::min(w, box.x2 - sx);
        if (bottom <= top || right <= left) continue;
        for (int y = top; y < bottom; ++y) {
            const int row_base = y * w;
            for (int x = left; x < right; ++x) {
                const int p = row_base + x;
                const size_t j = static_cast<size_t>(p >> 3);
                const uint8_t bit = static_cast<uint8_t>(1u << (p & 7));
                if ((b[j] & (a[j] | c[j]) & bit) != 0) {
                    ink.push_back(p);
                }
            }
        }
    }
    return ink;
}

double compute_overlap(const InkStrip& strip, const std::vector<int>& ink, int frame) {
    const auto& bits = strip.frame(static_cast<size_t>(frame));
    const size_t pb = strip.plane_bytes();
    if (bits.size() == 2 * pb) {
        int known = 0;
        int hit = 0;
        for (int p : ink) {
            const uint8_t bit = static_cast<uint8_t>(1u << (p & 7));
            const size_t j = static_cast<size_t>(p >> 3);
            if ((bits[pb + j] & bit) != 0) continue;
            ++known;
            if ((bits[j] & bit) != 0) ++hit;
        }
        return static_cast<double>(hit) / static_cast<double>(std::max(1, known));
    }
    int matches = 0;
    for (int p : ink) {
        if ((bits[static_cast<size_t>(p >> 3)] & (1u << (p & 7))) != 0) ++matches;
    }
    return static_cast<double>(matches) / static_cast<double>(std::max<size_t>(1, ink.size()));
}

std::vector<int> extract_gaps(const InkStrip& strip, const std::vector<int>& ink, int anchor) {
    const auto& bits = strip.frame(static_cast<size_t>(anchor));
    const size_t pb = strip.plane_bytes();
    const bool has_rejects = bits.size() == 2 * pb;
    const int w = strip.width();
    const int h = strip.height();
    const int radius = std::max(1, h / 16);

    std::vector<int> result;
    auto sample = [&](int q) {
        const size_t j = static_cast<size_t>(q >> 3);
        const uint8_t bit = static_cast<uint8_t>(1u << (q & 7));
        if (has_rejects && (bits[pb + j] & bit) != 0) return;
        if ((bits[j] & bit) == 0) result.push_back(q);
    };

    for (int p : ink) {
        const int x0 = p % w;
        const int y0 = p / w;
        if (x0 >= radius) sample(p - radius);
        if (x0 + radius < w) sample(p + radius);
        if (y0 >= radius) sample(p - radius * w);
        if (y0 + radius < h) sample(p + radius * w);
    }
    return result;
}

int trace_edge(
    const InkStrip& strip,
    const std::vector<int>& ink,
    int anchor,
    int step,
    const std::vector<int>& gaps,
    const SegmentationConfig& seg_cfg
) {
    const int count = static_cast<int>(strip.frame_count());
    int last = anchor;
    int i = anchor + step;
    constexpr double kMinimum = 0.32;

    while (i >= 0 && i < count) {
        const double covered = compute_overlap(strip, ink, i);
        if (covered >= kMinimum &&
            covered * (1.0 - kMinimum) >= compute_overlap(strip, gaps, i) * (1.0 + kMinimum)) {
            last = i;
        } else if (std::abs(last - i) >= 2) {
            break;
        }
        i += step;
    }

    // Extend weakly along the same surviving stroke subset without jumping a blank gap.
    const auto& last_bits = strip.frame(static_cast<size_t>(last));
    std::vector<int> visible;
    visible.reserve(ink.size());
    for (int p : ink) {
        if ((last_bits[static_cast<size_t>(p >> 3)] & (1u << (p & 7))) != 0) {
            visible.push_back(p);
        }
    }
    if (static_cast<int>(visible.size()) >= seg_cfg.minimum_matched_pixels) {
        for (int g = 0; g < seg_cfg.gap_tolerance_frames; ++g) {
            const int next = last + step;
            if (next < 0 || next >= count) break;
            if (compute_overlap(strip, visible, next) < 0.62) break;
            last = next;
        }
    }
    return last;
}

namespace {

int horizontal_span(const std::vector<PixelROI>& regions) {
    if (regions.empty()) return 0;
    int min_x = std::numeric_limits<int>::max();
    int max_x = std::numeric_limits<int>::min();
    for (const auto& r : regions) {
        min_x = std::min(min_x, r.x1);
        max_x = std::max(max_x, r.x2);
    }
    return max_x - min_x;
}

}  // namespace

std::optional<InkTrack> trace_sample(
    const InkStrip& strip,
    const OcrSample& sample,
    const SegmentationConfig& seg_cfg
) {
    if (strip.frame_count() == 0) return std::nullopt;
    const PixelROI& ocr_roi = strip.rois().ocr_roi;
    const PixelROI& diff_roi = strip.rois().diff_roi;
    const int h = strip.height();
    const int lo = static_cast<int>(strip.nearest(sample.candidate.start_sec));
    int hi = static_cast<int>(strip.nearest(sample.candidate.end_sec));
    if (sample.candidate.end_sec > strip.ends().back()) {
        hi = std::min(static_cast<int>(strip.frame_count()), hi + 1);
    }
    hi = std::min(static_cast<int>(strip.frame_count()), std::max(lo + 1, hi));
    const int anchor = static_cast<int>(strip.nearest(sample.pts));
    if (anchor < lo || anchor >= hi) return std::nullopt;

    std::vector<TextLine> lines;
    for (const auto& line : sample.lines) {
        if (line.roi.height() * 2 >= h &&
            line.roi.height() <= h * 2 &&
            line.roi.y1 + ocr_roi.y1 < diff_roi.y2 &&
            line.roi.y2 + ocr_roi.y1 > diff_roi.y1) {
            lines.push_back(line);
        }
    }
    std::sort(lines.begin(), lines.end(),
              [](const TextLine& a, const TextLine& b) { return a.roi.x1 < b.roi.x1; });

    std::string transcript;
    float max_conf = 0.0f;
    std::vector<PixelROI> regions;
    for (const auto& line : lines) {
        transcript += line.text;
        max_conf = std::max(max_conf, line.confidence);
        if (line.char_boxes.size() >= 2) {
            for (const auto& cb : line.char_boxes) {
                if (cb.bounds.valid()) {
                    PixelROI abs_r{ocr_roi.x1 + cb.bounds.x1, ocr_roi.y1 + cb.bounds.y1,
                                   ocr_roi.x1 + cb.bounds.x2, ocr_roi.y1 + cb.bounds.y2};
                    if (abs_r.valid()) regions.push_back(abs_r);
                }
            }
        } else if (line.roi.valid()) {
            PixelROI abs_r{ocr_roi.x1 + line.roi.x1, ocr_roi.y1 + line.roi.y1,
                           ocr_roi.x1 + line.roi.x2, ocr_roi.y1 + line.roi.y2};
            if (abs_r.valid()) regions.push_back(abs_r);
        }
    }

    const int center = diff_roi.x1 + diff_roi.width() / 2;
    const bool centered = !regions.empty() &&
                          regions.back().x2 >= center - h &&
                          regions.front().x1 <= center + h;
    const bool use_ocr_boxes = centered && horizontal_span(regions) >= diff_roi.width() / 2;
    const std::vector<PixelROI> box = use_ocr_boxes ? regions : std::vector<PixelROI>{diff_roi};

    int left = box.front().x1;
    int right = box.front().x2;
    for (const auto& r : box) {
        left = std::min(left, r.x1);
        right = std::max(right, r.x2);
    }

    const std::string text = centered ? transcript : "";
    const std::vector<int> ink = extract_support(strip, anchor, box, lo, hi);
    if (static_cast<int>(ink.size()) < seg_cfg.minimum_matched_pixels) {
        return std::nullopt;
    }

    const double density = static_cast<double>(ink.size()) /
                           static_cast<double>(h * std::max(h, right - left));
    const std::vector<int> gaps = extract_gaps(strip, ink, anchor);
    const int a = trace_edge(strip, ink, anchor, -1, gaps, seg_cfg);
    const int b = trace_edge(strip, ink, anchor, 1, gaps, seg_cfg);
    const double length = strip.end(static_cast<size_t>(b)) - strip.time(static_cast<size_t>(a));
    const double quality = std::min(density, 0.145) *
                           std::sqrt(static_cast<double>(std::max<size_t>(1, utf8_char_count(text)))) *
                           (1.0 + static_cast<double>(max_conf) * 0.35);

    InkTrack tr;
    tr.start = a;
    tr.end = b + 1;
    tr.anchor = anchor;
    tr.text = text;
    tr.confidence = max_conf;
    tr.strength = quality * length;
    tr.start_sec = strip.time(static_cast<size_t>(a));
    tr.end_sec = strip.end(static_cast<size_t>(b));
    tr.anchor_pts = strip.time(static_cast<size_t>(anchor));
    tr.anchor_jpeg = sample.anchor_jpeg;
    return tr;
}

void resolve_conflicts(std::vector<InkTrack>& tracks, const InkStrip& strip) {
    std::sort(tracks.begin(), tracks.end(),
              [](const InkTrack& a, const InkTrack& b) { return a.anchor < b.anchor; });
    const std::vector<PixelROI> diff_box{strip.rois().diff_roi};
    for (size_t j = 1; j < tracks.size(); ++j) {
        const auto& a = tracks[j - 1];
        const auto& b = tracks[j];
        if (a.end <= b.start || a.anchor >= b.anchor) continue;
        const auto left = extract_support(strip, a.anchor, diff_box, a.start, a.end);
        const auto right = extract_support(strip, b.anchor, diff_box, b.start, b.end);
        if (left.empty() || right.empty()) continue;

        const int lo = std::max(a.anchor + 1, b.start);
        const int hi = std::min(a.end, b.anchor);
        if (lo > hi) continue;

        int split = lo;
        double best = 0.0;
        double sum = 0.0;
        for (int f = lo; f < hi; ++f) {
            sum += compute_overlap(strip, left, f) - compute_overlap(strip, right, f);
            if (sum > best) {
                best = sum;
                split = f + 1;
            }
        }
        tracks[j - 1].end = split;
        tracks[j - 1].end_sec = strip.end(static_cast<size_t>(split - 1));
        tracks[j].start = split;
        tracks[j].start_sec = strip.time(static_cast<size_t>(split));
    }
}

std::vector<InkTrack> select_tracks(
    const std::vector<InkTrack>& all,
    const InkStrip& strip,
    const SegmentationConfig& seg_cfg,
    const InkLimits& limits
) {
    std::vector<InkTrack> ordered = all;
    std::sort(ordered.begin(), ordered.end(),
              [](const InkTrack& a, const InkTrack& b) { return a.strength > b.strength; });

    std::vector<InkTrack> keep;
    std::set<std::pair<int, int>> rejected;
    for (const auto& item : ordered) {
        if (item.strength <= 0.009) continue;
        if (item.end <= item.start || item.end > static_cast<int>(strip.frame_count())) continue;
        const double dur = strip.end(static_cast<size_t>(item.end - 1)) -
                           strip.time(static_cast<size_t>(item.start));
        if (dur < seg_cfg.min_segment_sec) continue;

        bool overlaps = false;
        for (const auto& kept : keep) {
            const int inter = std::min(kept.end, item.end) - std::max(kept.start, item.start);
            const int shorter = std::min(kept.end - kept.start, item.end - item.start);
            if (inter > shorter / 2) {
                overlaps = true;
                break;
            }
        }
        if (overlaps) continue;

        const auto key = std::make_pair(item.start, item.end);
        if (rejected.count(key)) continue;
        auto view = build_aligned_image(strip, item);
        if (!view || view->thickness > limits.max_relative_thickness ||
            view->boundary_load > limits.max_edge_load) {
            rejected.insert(key);
            continue;
        }
        keep.push_back(item);
    }

    resolve_conflicts(keep, strip);
    return keep;
}

}  // namespace spc
