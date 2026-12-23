// SPDX-License-Identifier: AGPL-3.0-or-later
#include "core/roi_deriver.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <sstream>
#include <stdexcept>

namespace spc {

RGBColor RGBColor::parse_hex(const std::string& raw) {
    std::string s = raw;
    if (!s.empty() && s.front() == '#') {
        s.erase(s.begin());
    }
    if (s.size() != 6) {
        throw std::invalid_argument("Color must be #RRGGBB: " + raw);
    }
    for (char c : s) {
        if (!std::isxdigit(static_cast<unsigned char>(c))) {
            throw std::invalid_argument("Invalid hex digit in color: " + raw);
        }
    }
    unsigned int val = 0;
    std::stringstream ss;
    ss << std::hex << s;
    ss >> val;
    RGBColor c;
    c.r = static_cast<uint8_t>((val >> 16) & 0xFF);
    c.g = static_cast<uint8_t>((val >> 8) & 0xFF);
    c.b = static_cast<uint8_t>(val & 0xFF);
    return c;
}

std::string RGBColor::to_hex() const {
    char buf[8];
    std::snprintf(buf, sizeof(buf), "#%02X%02X%02X", r, g, b);
    return std::string(buf);
}

PixelROI parse_roi(const std::string& raw) {
    // Accept both comma-separated (x1,y1,x2,y2) and colon-separated (x1:y1:x2:y2).
    std::string normalized = raw;
    for (char& ch : normalized) {
        if (ch == ':') ch = ',';
    }
    std::stringstream ss(normalized);
    std::string token;
    int vals[4] = {0, 0, 0, 0};
    int count = 0;
    while (std::getline(ss, token, ',')) {
        if (count >= 4) {
            throw std::invalid_argument("ROI must have exactly 4 integers: " + raw);
        }
        size_t pos = 0;
        int v = std::stoi(token, &pos);
        if (pos != token.size()) {
            throw std::invalid_argument("Invalid integer in ROI: " + raw);
        }
        vals[count++] = v;
    }
    if (count != 4) {
        throw std::invalid_argument("ROI must have exactly 4 integers: " + raw);
    }
    PixelROI roi{vals[0], vals[1], vals[2], vals[3]};
    if (!roi.valid()) {
        throw std::invalid_argument("ROI coordinates must satisfy 0 <= x1 < x2 and 0 <= y1 < y2: " + raw);
    }
    return roi;
}

DerivedROIs derive_rois(const PixelROI& tight_roi, int frame_width, int frame_height) {
    if (frame_width < 2 || frame_height < 2) {
        throw std::invalid_argument("Invalid video dimensions for ROI derivation");
    }
    if (!tight_roi.valid() || tight_roi.x2 > frame_width || tight_roi.y2 > frame_height) {
        throw std::invalid_argument("tight_roi is outside video frame bounds");
    }

    const int h = std::max(1, tight_roi.height());
    const int cx = frame_width / 2;

    // Scale monitoring band bounds relative to 1080p so 4K video keeps ~3-4 glyphs inside diffROI.
    const double scale = static_cast<double>(frame_height) / 1080.0;
    const int min_half = std::max(1, static_cast<int>(std::lround(90.0 * scale)));
    const int max_half = std::max(min_half, static_cast<int>(std::lround(140.0 * scale)));
    const int half_diff = std::clamp(h * 2, min_half, max_half);

    const int dx1 = std::max(0, cx - half_diff);
    const int dx2 = std::min(frame_width, cx + half_diff);
    PixelROI diff_roi{dx1, tight_roi.y1, dx2, tight_roi.y2};

    const int pad = std::max(2, static_cast<int>(std::lround(static_cast<double>(h) / 5.0)));
    const int oy1 = std::max(0, tight_roi.y1 - pad);
    const int oy2 = std::min(frame_height, tight_roi.y2 + pad);
    PixelROI ocr_roi{0, oy1, frame_width, oy2};

    return DerivedROIs{tight_roi, diff_roi, ocr_roi, h};
}

}  // namespace spc
