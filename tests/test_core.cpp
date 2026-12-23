// SPDX-License-Identifier: AGPL-3.0-or-later
#include "core/ink_read.hpp"
#include "core/ink_strip.hpp"
#include "core/ink_track.hpp"
#include "core/pixel_kernel.hpp"
#include "core/roi_deriver.hpp"
#include "core/segmenter.hpp"
#include "export/ass_writer.hpp"

#undef NDEBUG
#include <cassert>
#include <cmath>
#include <iostream>
#include <vector>

using namespace spc;

static void make_synthetic_nv12(
    int w, int h, uint8_t bg_y, uint8_t fg_y,
    int x1, int y1, int x2, int y2,
    std::vector<uint8_t>& y_plane, std::vector<uint8_t>& uv_plane
) {
    y_plane.assign(static_cast<size_t>(w) * h, bg_y);
    uv_plane.assign(static_cast<size_t>(w) * (h / 2), 128);
    // Draw crisp vertical strokes spaced apart so Black-hat contrast passes strongly.
    for (int y = y1; y < y2; ++y) {
        for (int x = x1; x < x2; ++x) {
            if (((x - x1) % 8) < 3) {
                y_plane[static_cast<size_t>(y) * w + x] = fg_y;
            }
        }
    }
}

static void nv12_to_yuv420p(
    int w, int h,
    const std::vector<uint8_t>& uv,
    std::vector<uint8_t>& u, std::vector<uint8_t>& v
) {
    u.assign(static_cast<size_t>(w / 2) * (h / 2), 128);
    v.assign(static_cast<size_t>(w / 2) * (h / 2), 128);
    for (int y = 0; y < h / 2; ++y) {
        for (int x = 0; x < w / 2; ++x) {
            u[static_cast<size_t>(y) * (w / 2) + x] = uv[static_cast<size_t>(y) * w + x * 2];
            v[static_cast<size_t>(y) * (w / 2) + x] = uv[static_cast<size_t>(y) * w + x * 2 + 1];
        }
    }
}

static void test_roi_deriver() {
    auto r1080 = derive_rois(parse_roi("500,960,1420,1015"), 1920, 1080);
    assert(r1080.glyph_height == 55);
    assert(r1080.diff_roi.width() == 220);  // 2 * (55 * 2) = 220 in [180, 280]
    assert(r1080.ocr_roi.x1 == 0 && r1080.ocr_roi.x2 == 1920);
    assert(r1080.ocr_roi.y1 < 960 && r1080.ocr_roi.y2 > 1015);

    auto r4k = derive_rois(parse_roi("1000,1920,2840,2030"), 3840, 2160);
    assert(r4k.glyph_height == 110);
    assert(r4k.diff_roi.width() == 440);  // 2 * (110 * 2) = 440 in [360, 560], NOT capped at 280!
    assert(r4k.ocr_roi.x1 == 0 && r4k.ocr_roi.x2 == 3840);

    auto r4k_tall = derive_rois(parse_roi("1000,1800,2840,1980"), 3840, 2160);
    assert(r4k_tall.diff_roi.width() == 560);  // clamped to 2 * round(140 * 2.0) = 560
    std::cout << "[PASS] roi_deriver\n";
}

static void test_edge_compensation() {
    auto white = edge_compensated_range(255, 20);
    assert(white.upper == 255);
    assert(white.lower == 215);  // 255 - 40 = 215, 2*20+1 = 41 values: [215, 255]
    assert(white.upper - white.lower + 1 == 41);

    auto black = edge_compensated_range(0, 20);
    assert(black.lower == 0);
    assert(black.upper == 40);
    assert(black.upper - black.lower + 1 == 41);

    auto mid = edge_compensated_range(128, 20);
    assert(mid.lower == 108 && mid.upper == 148);
    std::cout << "[PASS] edge_compensation\n";
}

static void test_nv12_and_yuv420p_equivalence() {
    const int w = 640, h = 120;
    std::vector<uint8_t> y_plane, uv_plane, u_plane, v_plane;
    make_synthetic_nv12(w, h, 16, 235, 160, 40, 480, 90, y_plane, uv_plane);
    nv12_to_yuv420p(w, h, uv_plane, u_plane, v_plane);

    YuvFrameView f_nv12{y_plane.data(), w, uv_plane.data(), w, nullptr, 0, w, h, PixelFormat::NV12, ColorMatrix::BT709};
    YuvFrameView f_420p{y_plane.data(), w, u_plane.data(), w / 2, v_plane.data(), w / 2, w, h, PixelFormat::YUV420P, ColorMatrix::BT709};

    PixelROI strip{0, 40, w, 90};
    const size_t pb = (static_cast<size_t>(w) * 50 + 7) / 8;
    std::vector<uint8_t> p1(pb * 2), p2(pb * 2);
    const bool ok1 = compute_foreground_strip(f_nv12, strip, 240, 400, {255, 255, 255}, 20, p1.data(), p1.size());
    const bool ok2 = compute_foreground_strip(f_420p, strip, 240, 400, {255, 255, 255}, 20, p2.data(), p2.size());
    assert(ok1 && ok2);
    assert(p1 == p2);

    cv::Mat bgr1 = extract_roi_bgr(f_nv12, strip);
    cv::Mat bgr2 = extract_roi_bgr(f_420p, strip);
    assert(cv::countNonZero(bgr1.reshape(1) != bgr2.reshape(1)) == 0);
    std::cout << "[PASS] nv12_yuv420p_equivalence\n";
}

static void test_strip_segmenter_and_tracking() {
    const int w = 640, h = 120;
    auto rois = derive_rois(PixelROI{160, 40, 480, 90}, w, h);

    std::vector<uint8_t> y_empty, uv_empty, y_a, uv_a, y_b, uv_b;
    make_synthetic_nv12(w, h, 16, 235, 0, 0, 0, 0, y_empty, uv_empty);
    make_synthetic_nv12(w, h, 16, 235, 160, 40, 480, 90, y_a, uv_a);
    // Shift strokes horizontally by 4px so segment B differs from segment A across the whole strip.
    make_synthetic_nv12(w, h, 16, 235, 164, 40, 484, 90, y_b, uv_b);

    InkStrip strip(rois, {255, 255, 255}, 20);
    const double dt = 1.0 / 30.0;
    for (int f = 0; f < 60; ++f) {
        const auto* yp = y_empty.data();
        const auto* uvp = uv_empty.data();
        if (f >= 5 && f < 25) { yp = y_a.data(); uvp = uv_a.data(); }
        else if (f >= 25 && f < 45) { yp = y_b.data(); uvp = uv_b.data(); }
        YuvFrameView view{yp, w, uvp, w, nullptr, 0, w, h, PixelFormat::NV12, ColorMatrix::BT709};
        strip.append_frame(view, f * dt, (f + 1) * dt);
    }

    auto candidates = split_strip_candidates(strip);
    assert(candidates.size() == 2);
    assert(std::abs(candidates[0].start_sec - 5 * dt) < 0.05);
    assert(std::abs(candidates[1].end_sec - 45 * dt) < 0.05);

    std::vector<InkTrack> tracks;
    for (const auto& c : candidates) {
        TextLine line;
        line.roi = PixelROI{160, 10, 480, 60};
        line.text = (c.index == 0) ? "Hello" : "World";
        line.confidence = 0.95f;
        line.char_boxes = {
            {"He", PixelROI{160, 10, 260, 60}},
            {"ll", PixelROI{260, 10, 380, 60}},
            {"o", PixelROI{380, 10, 480, 60}},
        };
        OcrSample sample{c, (c.start_sec + c.end_sec) / 2.0, {line}, {}};
        auto tr = trace_sample(strip, sample);
        assert(tr.has_value());
        tracks.push_back(*tr);
    }
    auto kept = select_tracks(tracks, strip);
    assert(kept.size() == 2);
    assert(kept[0].start == 5 && kept[0].end == 25);
    assert(kept[1].start == 25 && kept[1].end == 45);

    auto view = build_aligned_image(strip, kept[0]);
    assert(view.has_value() && !view->image.empty());
    assert(!view->retry_image().empty());
    std::cout << "[PASS] strip_segmenter_and_tracking\n";
}

static void test_ass_writer_truncation() {
    assert(format_ass_time(0.0) == "0:00:00.00");
    assert(format_ass_time(1.239) == "0:00:01.23");  // STRICT floor, never 1.24!
    assert(format_ass_time(59.999) == "0:00:59.99");
    assert(format_ass_time(3661.509) == "1:01:01.50");

    std::vector<SubtitleCue> cues = {
        {1, 1.239, 3.459, 2.0, "テスト {A}\nLine2", 0.98f, false, {}},
        {2, 4.000, 5.000, 4.5, "", 0.0f, true, {}}
    };
    std::string ass_keep = build_ass_document(cues, 1920, 1080, true);
    assert(ass_keep.find("PlayResX: 1920") != std::string::npos);
    assert(ass_keep.find("PlayResY: 1080") != std::string::npos);
    assert(ass_keep.find("Style: Default,sans-serif,48,&H00FFFFFF,&H000000FF,&H00000000") != std::string::npos);
    assert(ass_keep.find("Dialogue: 0,0:00:01.23,0:00:03.45,Default,,0,0,0,,テスト \\{A\\}\\NLine2") != std::string::npos);
    assert(ass_keep.find("Dialogue: 0,0:00:04.00,0:00:05.00,Default,,0,0,0,,[#2]") != std::string::npos);

    std::string ass_drop = build_ass_document(cues, 1920, 1080, false);
    assert(ass_drop.find("Dialogue: 0,0:00:01.23,0:00:03.45,Default,,0,0,0,,テスト \\{A\\}\\NLine2") != std::string::npos);
    assert(ass_drop.find("[#2]") == std::string::npos);

    assert(utf8_char_count("abc") == 3);
    assert(utf8_char_count("テスト") == 3);
    assert(utf8_char_count("AテBス") == 4);
    std::cout << "[PASS] ass_writer_truncation\n";
}

static void test_utf8_unicode_paths() {
    namespace fs = std::filesystem;
    const std::string fname = "subpipecli_test_\xE6\x97\xA5\xE6\x9C\xAC\xE8\xAA\x9E\xE3\x80\x9C\xE2\x99\xA1.ass";  // 日本語〜♡
    const fs::path target = fs::temp_directory_path() / path_from_utf8(fname);
    const std::string target_utf8 = path_to_utf8(target);
    assert(path_to_utf8(path_from_utf8(target_utf8)) == target_utf8);

    std::vector<SubtitleCue> cues = {
        {1, 0.50, 1.50, 1.0, "\xE6\xAD\x8C\xE3\x80\x9C\xE2\x99\xA1", 0.99f, false, {}}
    };
    write_ass_file(target_utf8, cues, 1920, 1080, true);
    assert(fs::exists(target));
    assert(fs::file_size(target) > 0);
    std::error_code ec;
    fs::remove(target, ec);
    std::cout << "[PASS] utf8_unicode_paths\n";
}

int main() {
    test_roi_deriver();
    test_edge_compensation();
    test_nv12_and_yuv420p_equivalence();
    test_strip_segmenter_and_tracking();
    test_ass_writer_truncation();
    test_utf8_unicode_paths();
    std::cout << "All core tests passed.\n";
    return 0;
}
