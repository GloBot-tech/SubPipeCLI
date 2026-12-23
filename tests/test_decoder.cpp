// SPDX-License-Identifier: AGPL-3.0-or-later
#include "core/ink_strip.hpp"
#include "core/roi_deriver.hpp"
#include "core/segmenter.hpp"
#include "media/decoder.hpp"

#undef NDEBUG
#include <cassert>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <string>
#include <vector>

using namespace spc;

static std::string make_synthetic_mp4() {
    const std::string path = (std::filesystem::temp_directory_path() / "subpipecli_decoder_test.mp4").string();
    // 2s @ 30fps, 640x360: thin white glyph-like strokes (<=6px wide) at [0.3, 0.9) and shifted at [1.1, 1.7)
    std::string vf;
    for (int x = 180; x < 460; x += 14) {
        vf += "drawbox=x=" + std::to_string(x) + ":y=260:w=5:h=40:color=white:t=fill:enable='between(t,0.3,0.9)',";
    }
    for (int x = 186; x < 466; x += 14) {
        vf += "drawbox=x=" + std::to_string(x) + ":y=260:w=5:h=40:color=white:t=fill:enable='between(t,1.1,1.7)',";
    }
    if (!vf.empty()) vf.pop_back();
    const std::string cmd =
        "ffmpeg -y -loglevel error -f lavfi -i color=c=black:s=640x360:r=30:d=2 -vf \"" + vf +
        "\" -c:v libx264 -pix_fmt yuv420p -movflags +faststart \"" + path + "\"";
    const int rc = std::system(cmd.c_str());
    if (rc != 0) {
        std::cerr << "[SKIP] ffmpeg CLI unavailable to generate synthetic MP4\n";
        return "";
    }
    return path;
}

static void run_backend_check(const std::string& path, DecoderBackend backend, HwAccelMode hw, const char* label) {
    auto meta = VideoDecoder::probe(path, backend);
    assert(meta.width == 640 && meta.height == 360);
    assert(std::abs(meta.source_fps - 30.0) < 0.1);

    auto rois = derive_rois(PixelROI{180, 260, 460, 300}, meta.width, meta.height);
    InkStrip strip(rois, {255, 255, 255}, 20);
    int frames = 0;
    double prev_pts = -1.0;

    std::string used = VideoDecoder::scan_frames(path, hw, [&](const DecodedFrameInfo& f) {
        assert(f.pts_sec > prev_pts);
        assert(f.end_sec >= f.pts_sec);
        prev_pts = f.pts_sec;
        strip.append_frame(f.yuv, f.pts_sec, f.end_sec);
        ++frames;
    }, backend);

    assert(frames == 60);
    auto candidates = split_strip_candidates(strip);
    assert(candidates.size() == 2);
    assert(std::abs(candidates[0].start_sec - 0.3) < 0.08);
    assert(std::abs(candidates[0].end_sec - 0.9) < 0.08);
    assert(std::abs(candidates[1].start_sec - 1.1) < 0.08);
    assert(std::abs(candidates[1].end_sec - 1.7) < 0.08);

    std::vector<double> req_pts = {candidates[0].representative_pts, candidates[1].representative_pts};
    int crops = 0;
    VideoDecoder::extract_crops_at_pts(path, hw, req_pts, rois.ocr_roi, [&](double, double, const cv::Mat& img) {
        assert(img.cols == rois.ocr_roi.width());
        assert(img.rows == rois.ocr_roi.height());
        ++crops;
    }, backend);
    assert(crops == 2);

    std::cout << "[PASS] " << label << " (used=" << used << ", frames=" << frames << ", cues=2)\n";
}

int main() {
    std::string path = make_synthetic_mp4();
    if (path.empty()) return 0;

    run_backend_check(path, DecoderBackend::FFmpeg, HwAccelMode::None, "ffmpeg_sw");
    run_backend_check(path, DecoderBackend::FFmpeg, HwAccelMode::Auto, "ffmpeg_hw_auto");
#if defined(__APPLE__)
    run_backend_check(path, DecoderBackend::AVFoundation, HwAccelMode::Auto, "avfoundation");
#endif
    std::remove(path.c_str());
    std::cout << "All decoder tests passed.\n";
    return 0;
}
