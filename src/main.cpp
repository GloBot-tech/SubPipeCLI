// SPDX-License-Identifier: AGPL-3.0-or-later
#include "core/ink_read.hpp"
#include "core/ink_strip.hpp"
#include "core/ink_track.hpp"
#include "core/roi_deriver.hpp"
#include "core/segmenter.hpp"
#include "core/types.hpp"
#include "export/ass_writer.hpp"
#include "media/decoder.hpp"
#include "ocr/ocr_engine.hpp"
#include "ocr/ocr_lang.hpp"
#include "ocr/setup_ocr.hpp"
#include "proofread/env_loader.hpp"
#include "proofread/multimodal_client.hpp"

#include <algorithm>
#include <filesystem>
#include <iostream>
#include <map>
#include <opencv2/imgcodecs.hpp>
#include <set>
#include <string>
#include <vector>

#if defined(_WIN32)
#include <windows.h>
#include <shellapi.h>
#endif

namespace fs = std::filesystem;

namespace {

#if defined(_WIN32)
std::vector<std::string> get_utf8_args(int argc, char** argv) {
    int wargc = 0;
    LPWSTR* wargv = CommandLineToArgvW(GetCommandLineW(), &wargc);
    if (!wargv || wargc <= 0) {
        return std::vector<std::string>(argv, argv + argc);
    }
    std::vector<std::string> args;
    args.reserve(static_cast<size_t>(wargc));
    for (int i = 0; i < wargc; ++i) {
        const int len = WideCharToMultiByte(CP_UTF8, 0, wargv[i], -1, nullptr, 0, nullptr, nullptr);
        if (len > 1) {
            std::string utf8(static_cast<size_t>(len - 1), '\0');
            WideCharToMultiByte(CP_UTF8, 0, wargv[i], -1, utf8.data(), len, nullptr, nullptr);
            args.push_back(std::move(utf8));
        } else {
            args.emplace_back();
        }
    }
    LocalFree(wargv);
    return args;
}
#else
std::vector<std::string> get_utf8_args(int argc, char** argv) {
    return std::vector<std::string>(argv, argv + argc);
}
#endif

void print_usage() {
    std::cout
        << "SubPipeCLI v0.1.0 (AGPLv3)\n"
        << "Cross-platform CLI tool for extracting frame-accurate hard-subtitles from video.\n\n"
        << "Usage:\n"
        << "  subpipecli -i <video> --roi <x1,y1,x2,y2> --color <#RRGGBB> --tolerance <1..255> --lang <codes> [options]\n"
        << "  subpipecli setup-ocr [--tier small|medium] [--mirror hf|modelscope] [--out-dir <dir>] [--yes]\n\n"
        << "Required:\n"
        << "  -i, --video <path>          Input video path\n"
        << "      --roi <x1,y1,x2,y2>     Tight box around one subtitle line (source pixels, top-left origin)\n"
        << "      --color <#RRGGBB>       Interior glyph fill color in hex (not outline color)\n"
        << "      --tolerance <1..255>    Per-channel tolerance (recommended: 14 white/black, 26 colored)\n"
        << "      --lang <code[,code...]> Ordered OCR languages (priority order, e.g. ja,en or zh-Hans,en)\n\n"
        << "Optional:\n"
        << "  -o, --output <path.ass>     Output ASS path (default: <video_stem>.ass)\n"
        << "      --llm-env <path>        Enable multimodal batch proofreading from a .env file\n"
        << "      --ocr auto|vision|ppocr OCR backend (auto: Vision on macOS arm64, PP-OCRv6 elsewhere)\n"
        << "      --hwaccel auto|none     Hardware video decode preference (default: auto)\n"
        << "      --device auto|gpu|cpu   PP-OCRv6 compute device preference (default: auto)\n"
        << "  -h, --help                  Show this help message\n"
        << "  -v, --version               Show version\n\n"
        << "Notes:\n"
        << "  - Scope: monochrome, centered, static hard-subtitles with a consistent single-line layout;\n"
        << "    inline multi-color or moving text is out of scope. Alternating single/dual lines can\n"
        << "    expand --roi height, though accuracy may degrade.\n"
        << "  - --roi uses absolute pixel corners x1,y1,x2,y2 (NOT x,y,w,h or 0..1 normalized coords);\n"
        << "    wrap full glyph height without clipping. Colon ':' is also accepted.\n"
        << "  - Recommended --tolerance: 14 for pure white/black; 26 for colored text.\n"
        << "  - Output is one ASS file (white text, black outline, centisecond floor-truncated timing).\n"
        << "    Offline runs keep empty OCR cues as [#N]; with --llm-env, cues still empty are dropped.\n\n"
        << "Multimodal Proofreading (.env schema for --llm-env, text-only; timestamps are read-only):\n"
        << "  Required keys: SUBPIPECLI_API_PROVIDER (openai|gemini), SUBPIPECLI_API_KEY,\n"
        << "                 SUBPIPECLI_API_MODEL\n"
        << "  Optional keys: SUBPIPECLI_API_BASE_URL (defaults to official endpoint per provider),\n"
        << "                 SUBPIPECLI_API_BATCH_SIZE (12), SUBPIPECLI_API_CONCURRENCY (2),\n"
        << "                 SUBPIPECLI_API_SCOPE (all|low_conf, default: all),\n"
        << "                 SUBPIPECLI_API_TIMEOUT_SEC (60)\n\n"
        << "External PP-OCRv6 Runtime:\n"
        << "  Override directory via SUBPIPECLI_OCR_DIR. Default lookup path:\n"
        << "    POSIX:   ${XDG_DATA_HOME:-~/.local/share}/subpipecli/ocr\n"
        << "    Windows: %LOCALAPPDATA%\\SubPipeCLI\\ocr\n\n"
        << "Examples:\n"
        << "  subpipecli -i input.mp4 --roi 520,966,1400,1033 --color \"#FFFFFF\" --tolerance 14 --lang ja,en\n"
        << "  subpipecli -i input.mp4 --roi 520,966,1400,1033 --color \"#FFE600\" --tolerance 26 --lang zh-Hans,en -o out.ass\n"
        << "  subpipecli -i input.mp4 --roi 520,966,1400,1033 --color \"#FFFFFF\" --tolerance 14 --lang ja,en --llm-env ./llm.env\n"
        << spc::format_supported_languages_help();
}

int handle_setup_ocr(const std::vector<std::string>& args) {
    spc::SetupOcrOptions opts;
    for (size_t i = 2; i < args.size(); ++i) {
        const std::string& arg = args[i];
        if (arg == "--tier" && i + 1 < args.size()) opts.tier = args[++i];
        else if (arg == "--mirror" && i + 1 < args.size()) opts.mirror = args[++i];
        else if (arg == "--out-dir" && i + 1 < args.size()) opts.out_dir = args[++i];
        else if (arg == "--yes" || arg == "-y") opts.assume_yes = true;
        else if (arg == "-h" || arg == "--help") {
            std::cout << "Usage: subpipecli setup-ocr [--tier small|medium] [--mirror hf|modelscope] [--out-dir <dir>] [--yes]\n";
            return 0;
        } else {
            std::cerr << "Unknown setup-ocr option: " << arg << "\n";
            return 2;
        }
    }
    return spc::run_setup_ocr(opts);
}

std::string default_output_path(const std::string& video_path) {
    const fs::path p = spc::path_from_utf8(video_path);
    std::u8string stem = p.stem().u8string();
    stem += u8".ass";
    return spc::path_to_utf8(p.parent_path() / fs::path(stem));
}

}  // namespace

int main(int argc, char** argv) {
#if defined(_WIN32)
    SetConsoleOutputCP(CP_UTF8);
#endif
    try {
        const std::vector<std::string> args = get_utf8_args(argc, argv);
        if (args.size() < 2) {
            print_usage();
            return 2;
        }
        const std::string& first = args[1];
        if (first == "-h" || first == "--help") {
            print_usage();
            return 0;
        }
        if (first == "-v" || first == "--version") {
            std::cout << "SubPipeCLI 0.1.0\n";
            return 0;
        }
        if (first == "setup-ocr") {
            return handle_setup_ocr(args);
        }

        std::string video_path;
        std::string roi_str;
        std::string color_str;
        std::string tol_str;
        std::string lang_str;
        std::string output_path;
        std::string llm_env_path;
        std::string ocr_str = "auto";
        std::string hw_str = "auto";
        std::string dev_str = "auto";

        for (size_t i = 1; i < args.size(); ++i) {
            const std::string& arg = args[i];
            auto need_val = [&](const char* flag) -> std::string {
                if (i + 1 >= args.size()) throw std::invalid_argument(std::string("Missing value for ") + flag);
                return args[++i];
            };
            if (arg == "-i" || arg == "--video") video_path = need_val("-i/--video");
            else if (arg == "--roi") roi_str = need_val("--roi");
            else if (arg == "--color") color_str = need_val("--color");
            else if (arg == "--tolerance") tol_str = need_val("--tolerance");
            else if (arg == "--lang" || arg == "--langs") lang_str = need_val("--lang");
            else if (arg == "-o" || arg == "--output") output_path = need_val("-o/--output");
            else if (arg == "--llm-env") llm_env_path = need_val("--llm-env");
            else if (arg == "--ocr") ocr_str = need_val("--ocr");
            else if (arg == "--hwaccel") hw_str = need_val("--hwaccel");
            else if (arg == "--device") dev_str = need_val("--device");
            else if (arg == "-h" || arg == "--help") { print_usage(); return 0; }
            else throw std::invalid_argument("Unknown option: " + arg);
        }

        if (video_path.empty() || roi_str.empty() || color_str.empty() || tol_str.empty() || lang_str.empty()) {
            print_usage();
            throw std::invalid_argument("Required arguments: --video, --roi, --color, --tolerance, --lang");
        }
        if (output_path.empty()) output_path = default_output_path(video_path);

        const spc::PixelROI tight_roi = spc::parse_roi(roi_str);
        const spc::RGBColor fg_color = spc::RGBColor::parse_hex(color_str);
        const int tolerance = std::stoi(tol_str);
        if (tolerance < 1 || tolerance > 255) {
            throw std::invalid_argument("--tolerance must be between 1 and 255");
        }
        const auto parsed_langs = spc::parse_languages(lang_str);

        spc::HwAccelMode hw_mode = spc::HwAccelMode::Auto;
        if (hw_str == "none") hw_mode = spc::HwAccelMode::None;
        else if (hw_str != "auto") throw std::invalid_argument("--hwaccel must be auto or none");

        spc::OcrOptions ocr_opts;
        ocr_opts.auto_detect_language = true;
        for (const auto& spec : parsed_langs) ocr_opts.languages.emplace_back(spec.code);
        if (ocr_str == "auto") ocr_opts.backend = spc::OcrBackendMode::Auto;
        else if (ocr_str == "vision") ocr_opts.backend = spc::OcrBackendMode::Vision;
        else if (ocr_str == "ppocr") ocr_opts.backend = spc::OcrBackendMode::Ppocr;
        else throw std::invalid_argument("--ocr must be auto, vision, or ppocr");

        if (dev_str == "auto") ocr_opts.device = spc::ComputeDevice::Auto;
        else if (dev_str == "gpu") ocr_opts.device = spc::ComputeDevice::Gpu;
        else if (dev_str == "cpu") ocr_opts.device = spc::ComputeDevice::Cpu;
        else throw std::invalid_argument("--device must be auto, gpu, or cpu");

        // Validate .env eagerly before spending time decoding long videos.
        std::optional<spc::LlmConfig> llm_cfg;
        if (!llm_env_path.empty()) {
            llm_cfg = spc::load_llm_env(llm_env_path);
        }

        auto ocr = spc::create_ocr_engine(ocr_opts);
        const spc::VideoMetadata meta = spc::VideoDecoder::probe(video_path);
        const spc::DerivedROIs rois = spc::derive_rois(tight_roi, meta.width, meta.height);

        std::cerr << "[subpipecli] Video: " << meta.width << "x" << meta.height
                  << " @ " << meta.source_fps << " fps (" << meta.codec_name << ")\n"
                  << "[subpipecli] Derived diffROI: " << rois.diff_roi.x1 << "," << rois.diff_roi.y1
                  << "," << rois.diff_roi.x2 << "," << rois.diff_roi.y2
                  << " | ocrROI: " << rois.ocr_roi.x1 << "," << rois.ocr_roi.y1
                  << "," << rois.ocr_roi.x2 << "," << rois.ocr_roi.y2 << "\n"
                  << "[subpipecli] OCR backend: " << ocr->name()
                  << " | lang: " << spc::join_language_codes(parsed_langs) << "\n";

        // Pass 1: Frame-by-frame strip extraction and initial voted segmentation.
        spc::InkStrip strip(rois, fg_color, tolerance);
        std::string dec_used = spc::VideoDecoder::scan_frames(video_path, hw_mode, [&](const spc::DecodedFrameInfo& f) {
            strip.append_frame(f.yuv, f.pts_sec, f.end_sec);
        });
        std::cerr << "[subpipecli] Pass 1 complete (" << dec_used << ", "
                  << strip.frame_count() << " frames)\n";

        const spc::SegmentationConfig seg_cfg;
        const auto candidates = spc::split_strip_candidates(strip, seg_cfg);
        if (candidates.empty()) {
            spc::write_ass_file(output_path, {}, meta.width, meta.height);
            std::cerr << "[subpipecli] No subtitle candidates detected. Wrote empty ASS: " << output_path << "\n";
            return 0;
        }

        // Pass 2: Extract midpoint + representative crops in a single sequential pass.
        std::set<double> pts_set;
        std::vector<std::pair<spc::DiffCandidate, double>> jobs;
        for (const auto& c : candidates) {
            const double mid = (c.start_sec + c.end_sec) * 0.5;
            const double mid_pts = strip.time(strip.nearest(mid));
            pts_set.insert(mid_pts);
            pts_set.insert(c.representative_pts);
            jobs.emplace_back(c, mid_pts);
            if (std::abs(c.representative_pts - mid_pts) > 1e-6) {
                jobs.emplace_back(c, c.representative_pts);
            }
        }
        std::vector<double> sorted_pts(pts_set.begin(), pts_set.end());

        std::map<double, std::vector<spc::TextLine>> lines_by_pts;
        std::map<double, std::vector<uint8_t>> jpegs_by_pts;
        const bool keep_jpegs = llm_cfg.has_value();

        spc::VideoDecoder::extract_crops_at_pts(
            video_path, hw_mode, sorted_pts, rois.ocr_roi,
            [&](double req_pts, double, const cv::Mat& crop) {
                lines_by_pts[req_pts] = ocr->locate(crop, rois.ocr_roi.width(), rois.ocr_roi.height());
                if (keep_jpegs) {
                    std::vector<uint8_t> jpg;
                    std::vector<int> params = {cv::IMWRITE_JPEG_QUALITY, 90};
                    if (cv::imencode(".jpg", crop, jpg, params)) {
                        jpegs_by_pts[req_pts] = std::move(jpg);
                    }
                }
            });

        std::vector<spc::InkTrack> all_tracks;
        for (const auto& [cand, pts] : jobs) {
            spc::OcrSample sample;
            sample.candidate = cand;
            sample.pts = pts;
            if (auto it = lines_by_pts.find(pts); it != lines_by_pts.end()) sample.lines = it->second;
            if (keep_jpegs) {
                if (auto it = jpegs_by_pts.find(pts); it != jpegs_by_pts.end()) sample.anchor_jpeg = it->second;
            }
            if (auto tr = spc::trace_sample(strip, sample, seg_cfg)) {
                all_tracks.push_back(std::move(*tr));
            }
        }

        auto kept = spc::select_tracks(all_tracks, strip, seg_cfg, spc::InkLimits{});

        // Pass 2b: Temporal-frequency aligned image re-OCR and consensus voting.
        std::vector<spc::SubtitleCue> cues;
        cues.reserve(kept.size());
        for (size_t i = 0; i < kept.size(); ++i) {
            auto& tr = kept[i];
            bool low_conf = (tr.confidence < 0.70f || tr.text.empty());
            if (auto view = spc::build_aligned_image(strip, tr)) {
                std::string aligned_text = ocr->recognize_line(view->image);
                if (aligned_text.empty()) {
                    cv::Mat retry = view->retry_image();
                    if (!retry.empty()) aligned_text = ocr->recognize_line(retry);
                }

                std::map<std::string, std::set<int>> votes;
                for (const auto& cand_tr : all_tracks) {
                    if (cand_tr.anchor >= tr.start && cand_tr.anchor < tr.end && !cand_tr.text.empty()) {
                        votes[cand_tr.text].insert(cand_tr.anchor);
                    }
                }
                std::string popular = tr.text;
                size_t best_votes = 0;
                for (const auto& [txt, anchors] : votes) {
                    if (anchors.size() > best_votes) {
                        best_votes = anchors.size();
                        popular = txt;
                    }
                }

                const size_t popular_chars = spc::utf8_char_count(popular);
                const size_t aligned_chars = spc::utf8_char_count(aligned_text);
                if (aligned_text.empty() ||
                    (best_votes >= 2 && popular_chars >= aligned_chars &&
                     static_cast<double>(popular_chars) <= view->span * 1.55)) {
                    if (popular != aligned_text && !aligned_text.empty()) low_conf = true;
                    tr.text = popular;
                } else {
                    if (tr.text != aligned_text && !tr.text.empty()) low_conf = true;
                    tr.text = aligned_text;
                }
            }
            if (tr.text.empty()) low_conf = true;
            cues.push_back(spc::SubtitleCue{
                static_cast<int>(i + 1),
                tr.start_sec,
                tr.end_sec,
                tr.anchor_pts,
                tr.text,
                tr.confidence,
                low_conf,
                std::move(tr.anchor_jpeg)
            });
        }

        // Pass 3 (optional): External multimodal proofreading strictly over text.
        const bool api_proofread = llm_cfg.has_value();
        if (api_proofread) {
            std::cerr << "[subpipecli] Running multimodal proofreading (" << llm_cfg->provider
                      << " / " << llm_cfg->model << ")...\n";
            auto ps = spc::proofread_cues(cues, *llm_cfg);
            std::cerr << "[subpipecli] Proofreading done: requested=" << ps.requested_cues
                      << " updated=" << ps.updated_cues
                      << " failed_batches=" << ps.failed_batches << "/" << ps.total_batches << "\n";
        }

        // Before API proofreading, keep empty OCR cues as [#N] placeholders;
        // after API proofreading, drop cues that remain empty.
        const bool keep_empty = !api_proofread;
        size_t empty_count = 0;
        for (const auto& c : cues) {
            if (c.text.empty()) ++empty_count;
        }
        const size_t written_count = keep_empty ? cues.size() : (cues.size() - empty_count);
        spc::write_ass_file(output_path, cues, meta.width, meta.height, keep_empty);
        std::cerr << "[subpipecli] Wrote " << written_count << " cues to " << output_path;
        if (empty_count > 0) {
            std::cerr << (keep_empty ? " (including " : " (dropped ")
                      << empty_count << " empty)";
        }
        std::cerr << "\n";
        return 0;
    } catch (const std::exception& e) {
        std::cerr << "error: " << e.what() << "\n";
        return 2;
    }
}
