// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace spc {

struct PixelROI {
    int x1 = 0;
    int y1 = 0;
    int x2 = 0;
    int y2 = 0;

    int width() const { return x2 - x1; }
    int height() const { return y2 - y1; }
    int area() const { return width() * height(); }
    bool valid() const { return x1 >= 0 && y1 >= 0 && x2 > x1 && y2 > y1; }

    bool operator==(const PixelROI& o) const {
        return x1 == o.x1 && y1 == o.y1 && x2 == o.x2 && y2 == o.y2;
    }
    bool operator<(const PixelROI& o) const {
        if (x1 != o.x1) return x1 < o.x1;
        if (y1 != o.y1) return y1 < o.y1;
        if (x2 != o.x2) return x2 < o.x2;
        return y2 < o.y2;
    }
};

struct RGBColor {
    uint8_t r = 255;
    uint8_t g = 255;
    uint8_t b = 255;

    static RGBColor parse_hex(const std::string& raw);
    std::string to_hex() const;
};

enum class PixelFormat {
    NV12,      // 2-plane: Y, interleaved UV
    YUV420P    // 3-plane: Y, U, V
};

enum class ColorMatrix {
    BT601 = 0,
    BT709 = 1
};

struct VideoMetadata {
    std::string path;
    std::string codec_name;
    int width = 0;
    int height = 0;
    double source_fps = 0.0;
    double duration_sec = 0.0;
};

struct CharacterBox {
    std::string text;
    PixelROI bounds;
};

struct TextLine {
    PixelROI roi;
    std::string text;
    float confidence = 0.0f;
    std::vector<CharacterBox> char_boxes;
};

struct DiffCandidate {
    int index = 0;
    double start_sec = 0.0;
    double end_sec = 0.0;
    double representative_pts = 0.0;
    int representative_matched_pixels = 0;
    bool uses_inverted_mask = false;
};

struct InkLimits {
    double max_relative_thickness = 0.17;
    double max_edge_load = 1.25;
};

struct SegmentationConfig {
    int minimum_matched_pixels = 20;
    int gap_tolerance_frames = 3;
    double min_segment_sec = 0.20;
    double invert_mask_coverage_at_least = 0.55;
    double stable_iou = 0.95;
    double forced_split_iou = 0.55;
    double gaussian_sigma = 6.0;
    uint8_t absolute_peak_density_minimum = 90;
    double peak_component_level_ratio = 0.5;
    double min_peak_area_per_glyph_sq = 0.16;
    double min_peak_edge_distance_glyph_heights = 0.10;
};

struct InkTrack {
    int start = 0;
    int end = 0;      // exclusive frame index
    int anchor = 0;   // best representative frame index
    std::string text;
    float confidence = 0.0f;
    double strength = 0.0;
    double start_sec = 0.0;
    double end_sec = 0.0;
    double anchor_pts = 0.0;
    std::vector<uint8_t> anchor_jpeg;  // in-memory crop for optional multimodal proofreading
};

struct SubtitleCue {
    int index = 0;
    double start_sec = 0.0;
    double end_sec = 0.0;
    double anchor_pts = 0.0;
    std::string text;
    float confidence = 0.0f;
    bool low_confidence = false;
    std::vector<uint8_t> anchor_jpeg;
};

struct DerivedROIs {
    PixelROI tight_roi;
    PixelROI diff_roi;
    PixelROI ocr_roi;
    int glyph_height = 0;
};

// Counts UTF-8 code points (excluding continuation bytes 10xxxxxx).
inline size_t utf8_char_count(const std::string& s) {
    size_t count = 0;
    for (unsigned char c : s) {
        if ((c & 0xC0) != 0x80) ++count;
    }
    return count;
}

// Lossless UTF-8 <-> std::filesystem::path conversion independent of Windows ANSI code page.
inline std::filesystem::path path_from_utf8(const std::string& utf8) {
    return std::filesystem::path(
        std::u8string_view(reinterpret_cast<const char8_t*>(utf8.data()), utf8.size()));
}

inline std::string path_to_utf8(const std::filesystem::path& p) {
    const auto u8 = p.u8string();
    return std::string(reinterpret_cast<const char*>(u8.data()), u8.size());
}

}  // namespace spc
