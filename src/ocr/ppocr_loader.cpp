// SPDX-License-Identifier: AGPL-3.0-or-later
#include "ocr/ppocr_loader.hpp"

#include "onnxruntime/onnxruntime_c_api.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <opencv2/core/version.hpp>
#include <opencv2/imgproc.hpp>
#if CV_VERSION_MAJOR >= 5
#include <opencv2/geometry/2d.hpp>
#endif
#include <stdexcept>
#include <vector>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
using LibHandle = HMODULE;
#else
#include <dlfcn.h>
using LibHandle = void*;
#endif

namespace spc {
namespace fs = std::filesystem;

int bucket_rec_width(int scaled_width) {
    static constexpr int kBuckets[] = {160, 320, 640, 960, 1280, 1920};
    const int w = std::max(32, scaled_width);
    for (int b : kBuckets) {
        if (w <= b) return b;
    }
    return ((w + 63) / 64) * 64;
}

TextLine ctc_decode_with_boxes(
    const float* data,
    int time_steps,
    int vocab_size,
    const std::vector<std::string>& dict,
    const PixelROI& line_roi,
    int crop_width_used,
    int padded_width,
    bool apply_softmax
) {
    TextLine line;
    line.roi = line_roi;
    if (!data || time_steps <= 0 || vocab_size <= 0 || dict.empty()) return line;

    const double effective_padded = static_cast<double>(std::max(1, padded_width));
    const double effective_crop = static_cast<double>(std::max(1, crop_width_used));
    const double scale_x = static_cast<double>(line_roi.width()) / effective_crop;

    int prev_idx = 0;  // index 0 is CTC blank in PaddleOCR models
    double conf_sum = 0.0;
    int char_count = 0;
    std::vector<float> softmax_buf;
    if (apply_softmax) softmax_buf.resize(static_cast<size_t>(vocab_size));

    int cur_start = -1;
    int cur_end = -1;
    int cur_idx = 0;

    auto flush_char = [&]() {
        if (cur_start < 0 || cur_idx <= 0) return;
        const size_t dict_pos = static_cast<size_t>(cur_idx - 1);
        std::string token = (dict_pos < dict.size()) ? dict[dict_pos] : "";
        if (token.empty()) return;

        line.text += token;

        // Map active CTC time steps [cur_start, cur_end] back into line_roi pixel coordinates.
        const double col_w = effective_padded / static_cast<double>(time_steps);
        const double raw_x1 = std::max(0.0, (static_cast<double>(cur_start) * col_w));
        const double raw_x2 = std::min(effective_crop, (static_cast<double>(cur_end + 1) * col_w));
        const int x1 = std::max(line_roi.x1, std::min(line_roi.x2 - 1, line_roi.x1 + static_cast<int>(std::floor(raw_x1 * scale_x))));
        const int x2 = std::max(x1 + 1, std::min(line_roi.x2, line_roi.x1 + static_cast<int>(std::ceil(raw_x2 * scale_x))));
        CharacterBox cb;
        cb.text = std::move(token);
        cb.bounds = PixelROI{x1, line_roi.y1, x2, line_roi.y2};
        line.char_boxes.push_back(std::move(cb));

        cur_start = -1;
        cur_end = -1;
        cur_idx = 0;
    };

    for (int t = 0; t < time_steps; ++t) {
        const float* row = data + static_cast<size_t>(t) * vocab_size;
        const float* probs = row;
        if (apply_softmax) {
            float max_v = row[0];
            for (int c = 1; c < vocab_size; ++c) max_v = std::max(max_v, row[c]);
            float sum = 0.0f;
            for (int c = 0; c < vocab_size; ++c) {
                softmax_buf[static_cast<size_t>(c)] = std::exp(row[c] - max_v);
                sum += softmax_buf[static_cast<size_t>(c)];
            }
            const float inv = (sum > 0.0f) ? (1.0f / sum) : 0.0f;
            for (int c = 0; c < vocab_size; ++c) softmax_buf[static_cast<size_t>(c)] *= inv;
            probs = softmax_buf.data();
        }

        int best_idx = 0;
        float best_val = probs[0];
        for (int c = 1; c < vocab_size; ++c) {
            if (probs[c] > best_val) {
                best_val = probs[c];
                best_idx = c;
            }
        }

        if (best_idx == 0) {
            flush_char();
        } else if (best_idx == prev_idx && cur_idx == best_idx) {
            cur_end = t;
            conf_sum += best_val;
            ++char_count;
        } else {
            flush_char();
            cur_start = t;
            cur_end = t;
            cur_idx = best_idx;
            conf_sum += best_val;
            ++char_count;
        }
        prev_idx = best_idx;
    }
    flush_char();

    if (char_count > 0) {
        line.confidence = static_cast<float>(conf_sum / static_cast<double>(char_count));
    }
    return line;
}

std::vector<PixelROI> dbnet_extract_line_boxes(
    const cv::Mat& prob_map,
    int orig_width,
    int orig_height,
    float threshold,
    float box_threshold,
    float unclip_ratio
) {
    if (prob_map.empty() || orig_width <= 0 || orig_height <= 0) return {};
    cv::Mat f32;
    if (prob_map.type() == CV_32FC1) {
        f32 = prob_map;
    } else {
        prob_map.convertTo(f32, CV_32FC1);
    }

    cv::Mat binary;
    cv::threshold(f32, binary, threshold, 255.0, cv::THRESH_BINARY);
    binary.convertTo(binary, CV_8UC1);

    std::vector<std::vector<cv::Point>> contours;
    cv::findContours(binary, contours, cv::RETR_LIST, cv::CHAIN_APPROX_SIMPLE);

    const double sx = static_cast<double>(orig_width) / static_cast<double>(f32.cols);
    const double sy = static_cast<double>(orig_height) / static_cast<double>(f32.rows);
    std::vector<PixelROI> boxes;

    for (const auto& contour : contours) {
        if (contour.size() < 4) continue;
        cv::Rect rect = cv::boundingRect(contour);
        if (rect.width < 3 || rect.height < 3) continue;

        cv::Mat mask = cv::Mat::zeros(rect.height, rect.width, CV_8UC1);
        std::vector<cv::Point> shifted;
        shifted.reserve(contour.size());
        for (const auto& pt : contour) {
            shifted.emplace_back(pt.x - rect.x, pt.y - rect.y);
        }
        cv::fillPoly(mask, std::vector<std::vector<cv::Point>>{shifted}, cv::Scalar(255));
        const double mean_score = cv::mean(f32(rect), mask)[0];
        if (mean_score < box_threshold) continue;

        const double area = cv::contourArea(contour);
        const double perim = cv::arcLength(contour, true);
        if (perim <= 0.0) continue;
        const double expand = (area * unclip_ratio) / perim;

        const int x1 = std::max(0, static_cast<int>(std::floor((rect.x - expand) * sx)));
        const int y1 = std::max(0, static_cast<int>(std::floor((rect.y - expand) * sy)));
        const int x2 = std::min(orig_width, static_cast<int>(std::ceil((rect.x + rect.width + expand) * sx)));
        const int y2 = std::min(orig_height, static_cast<int>(std::ceil((rect.y + rect.height + expand) * sy)));
        PixelROI roi{x1, y1, x2, y2};
        if (roi.valid()) boxes.push_back(roi);
    }

    std::sort(boxes.begin(), boxes.end(), [](const PixelROI& a, const PixelROI& b) {
        if (a.y1 != b.y1) return a.y1 < b.y1;
        return a.x1 < b.x1;
    });
    return boxes;
}

namespace {

LibHandle open_shared_lib(const fs::path& path) {
#if defined(_WIN32)
    return LoadLibraryW(path.wstring().c_str());
#else
    return dlopen(path.c_str(), RTLD_LAZY | RTLD_LOCAL);
#endif
}

void* lookup_symbol(LibHandle lib, const char* name) {
#if defined(_WIN32)
    return reinterpret_cast<void*>(GetProcAddress(lib, name));
#else
    return dlsym(lib, name);
#endif
}

void close_shared_lib(LibHandle lib) {
    if (!lib) return;
#if defined(_WIN32)
    FreeLibrary(lib);
#else
    dlclose(lib);
#endif
}

std::vector<std::string> load_dict(const fs::path& dict_path) {
    std::ifstream in(dict_path);
    if (!in) throw std::runtime_error("Cannot open PP-OCRv6 dictionary: " + dict_path.string());
    std::vector<std::string> dict;
    std::string line;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        dict.push_back(line);
    }
    // PaddleOCR appends a space character slot at the end of the dictionary.
    dict.emplace_back(" ");
    return dict;
}

fs::path find_ort_library(const fs::path& dir) {
#if defined(_WIN32)
    const char* names[] = {"onnxruntime.dll"};
#elif defined(__APPLE__)
    const char* names[] = {"libonnxruntime.dylib", "libonnxruntime.1.dylib"};
#else
    const char* names[] = {"libonnxruntime.so", "libonnxruntime.so.1"};
#endif
    for (const char* n : names) {
        fs::path p = dir / n;
        if (fs::exists(p)) return p;
    }
    return {};
}

class PpocrOrtEngine final : public OcrEngine {
public:
    PpocrOrtEngine(
        const fs::path& ocr_dir,
        ComputeDevice device
    ) {
        const fs::path ort_path = find_ort_library(ocr_dir);
        const fs::path det_path = ocr_dir / "det.onnx";
        const fs::path rec_path = ocr_dir / "rec.onnx";
        const fs::path dict_path = ocr_dir / "ppocrv6_dict.txt";

        if (ort_path.empty() || !fs::exists(det_path) || !fs::exists(rec_path) || !fs::exists(dict_path)) {
            throw std::runtime_error(
                "PP-OCRv6 external runtime/models not found in: " + ocr_dir.string() + "\n"
                "Run `subpipecli setup-ocr` for guided installation (choose small or medium tier)."
            );
        }

        dict_ = load_dict(dict_path);
        lib_ = open_shared_lib(ort_path);
        if (!lib_) {
            throw std::runtime_error("Failed to dynamically load ONNX Runtime from: " + ort_path.string());
        }

        using GetApiBaseFn = const OrtApiBase*(ORT_API_CALL*)();
        auto get_base = reinterpret_cast<GetApiBaseFn>(lookup_symbol(lib_, "OrtGetApiBase"));
        if (!get_base) {
            close_shared_lib(lib_);
            lib_ = nullptr;
            throw std::runtime_error("Loaded library does not export OrtGetApiBase: " + ort_path.string());
        }

        const OrtApiBase* base = get_base();
        for (uint32_t ver = ORT_API_VERSION; ver >= 17 && !api_; --ver) {
            api_ = base->GetApi(ver);
        }
        if (!api_) {
            close_shared_lib(lib_);
            lib_ = nullptr;
            throw std::runtime_error("Incompatible ONNX Runtime C API version in: " + ort_path.string());
        }

        check(api_->CreateEnv(ORT_LOGGING_LEVEL_ERROR, "subpipecli", &env_));
        check(api_->CreateCpuMemoryInfo(OrtArenaAllocator, OrtMemTypeDefault, &mem_info_));

        try {
            init_sessions(det_path, rec_path, device);
        } catch (...) {
            if (device == ComputeDevice::Auto) {
                std::cerr << "[subpipecli] GPU execution provider unavailable, falling back to CPU\n";
                release_sessions();
                init_sessions(det_path, rec_path, ComputeDevice::Cpu);
            } else {
                cleanup();
                throw;
            }
        }
    }

    ~PpocrOrtEngine() override { cleanup(); }

    std::string name() const override { return "ppocr_v6:" + ep_name_; }

    std::vector<TextLine> locate(const cv::Mat& bgr_crop, int target_width, int target_height) override {
        if (bgr_crop.empty()) return {};
        const auto line_boxes = run_det(bgr_crop, target_width, target_height);
        std::vector<TextLine> results;
        for (const auto& box : line_boxes) {
            // Map target box back into bgr_crop coordinates to extract the line strip.
            const double sx = static_cast<double>(bgr_crop.cols) / std::max(1, target_width);
            const double sy = static_cast<double>(bgr_crop.rows) / std::max(1, target_height);
            const int cx1 = std::max(0, static_cast<int>(std::floor(box.x1 * sx)));
            const int cy1 = std::max(0, static_cast<int>(std::floor(box.y1 * sy)));
            const int cx2 = std::min(bgr_crop.cols, static_cast<int>(std::ceil(box.x2 * sx)));
            const int cy2 = std::min(bgr_crop.rows, static_cast<int>(std::ceil(box.y2 * sy)));
            if (cx2 <= cx1 || cy2 <= cy1) continue;
            cv::Mat strip = bgr_crop(cv::Rect(cx1, cy1, cx2 - cx1, cy2 - cy1));
            TextLine line = run_rec(strip, box);
            if (!line.text.empty()) results.push_back(std::move(line));
        }
        return results;
    }

    std::string recognize_line(const cv::Mat& image) override {
        if (image.empty()) return "";
        cv::Mat bgr;
        if (image.channels() == 1) {
            cv::cvtColor(image, bgr, cv::COLOR_GRAY2BGR);
        } else {
            bgr = image;
        }
        return run_rec(bgr, PixelROI{0, 0, bgr.cols, bgr.rows}).text;
    }

private:
    void check(OrtStatus* status) {
        if (!status) return;
        std::string msg = api_->GetErrorMessage(status);
        api_->ReleaseStatus(status);
        throw std::runtime_error("ONNX Runtime error: " + msg);
    }

    void append_preferred_ep(OrtSessionOptions* opts, ComputeDevice device) {
        ep_name_ = "cpu";
        if (device == ComputeDevice::Cpu) return;

#if defined(_WIN32)
        using AppendDmlFn = OrtStatus*(ORT_API_CALL*)(OrtSessionOptions*, int);
        if (auto fn = reinterpret_cast<AppendDmlFn>(lookup_symbol(lib_, "OrtSessionOptionsAppendExecutionProvider_DML"))) {
            OrtStatus* st = fn(opts, 0);
            if (!st) { ep_name_ = "directml"; return; }
            api_->ReleaseStatus(st);
        }
#endif
#if defined(__APPLE__)
        using AppendCoremlFn = OrtStatus*(ORT_API_CALL*)(OrtSessionOptions*, uint32_t);
        if (auto fn = reinterpret_cast<AppendCoremlFn>(lookup_symbol(lib_, "OrtSessionOptionsAppendExecutionProvider_CoreML"))) {
            OrtStatus* st = fn(opts, 0);
            if (!st) { ep_name_ = "coreml"; return; }
            api_->ReleaseStatus(st);
        }
#endif
#if defined(__linux__) || defined(_WIN32)
        using AppendCudaFn = OrtStatus*(ORT_API_CALL*)(OrtSessionOptions*, int);
        if (auto fn = reinterpret_cast<AppendCudaFn>(lookup_symbol(lib_, "OrtSessionOptionsAppendExecutionProvider_CUDA"))) {
            OrtStatus* st = fn(opts, 0);
            if (!st) { ep_name_ = "cuda"; return; }
            api_->ReleaseStatus(st);
        }
#endif
        if (device == ComputeDevice::Gpu) {
            throw std::runtime_error("Requested GPU execution provider is not available in loaded ONNX Runtime");
        }
    }

    void init_sessions(const fs::path& det_path, const fs::path& rec_path, ComputeDevice device) {
        OrtSessionOptions* opts = nullptr;
        check(api_->CreateSessionOptions(&opts));
        check(api_->SetSessionGraphOptimizationLevel(opts, ORT_ENABLE_ALL));
        append_preferred_ep(opts, device);

#if defined(_WIN32)
        OrtStatus* st1 = api_->CreateSession(env_, det_path.wstring().c_str(), opts, &det_session_);
        OrtStatus* st2 = st1 ? nullptr : api_->CreateSession(env_, rec_path.wstring().c_str(), opts, &rec_session_);
#else
        OrtStatus* st1 = api_->CreateSession(env_, det_path.c_str(), opts, &det_session_);
        OrtStatus* st2 = st1 ? nullptr : api_->CreateSession(env_, rec_path.c_str(), opts, &rec_session_);
#endif
        api_->ReleaseSessionOptions(opts);
        check(st1);
        check(st2);

        OrtAllocator* alloc = nullptr;
        check(api_->GetAllocatorWithDefaultOptions(&alloc));
        auto read_io_names = [&](OrtSession* sess, std::string& in_name, std::string& out_name) {
            char* n_in = nullptr;
            char* n_out = nullptr;
            check(api_->SessionGetInputName(sess, 0, alloc, &n_in));
            check(api_->SessionGetOutputName(sess, 0, alloc, &n_out));
            in_name = n_in;
            out_name = n_out;
            check(api_->AllocatorFree(alloc, n_in));
            check(api_->AllocatorFree(alloc, n_out));
        };
        read_io_names(det_session_, det_in_, det_out_);
        read_io_names(rec_session_, rec_in_, rec_out_);
    }

    std::vector<PixelROI> run_det(const cv::Mat& bgr, int target_w, int target_h) {
        const int dst_w = std::max(32, ((bgr.cols + 31) / 32) * 32);
        const int dst_h = std::max(32, ((bgr.rows + 31) / 32) * 32);
        cv::Mat resized;
        cv::resize(bgr, resized, cv::Size(dst_w, dst_h));

        const int plane = dst_w * dst_h;
        std::vector<float> input_data(static_cast<size_t>(3) * plane);
        constexpr float mean[3] = {0.485f, 0.456f, 0.406f};
        constexpr float inv_std[3] = {1.0f / 0.229f, 1.0f / 0.224f, 1.0f / 0.225f};
        for (int y = 0; y < dst_h; ++y) {
            const uint8_t* row = resized.ptr<uint8_t>(y);
            for (int x = 0; x < dst_w; ++x) {
                const int idx = y * dst_w + x;
                // BGR -> RGB normalized
                input_data[idx] = (row[x * 3 + 2] / 255.0f - mean[0]) * inv_std[0];
                input_data[plane + idx] = (row[x * 3 + 1] / 255.0f - mean[1]) * inv_std[1];
                input_data[2 * plane + idx] = (row[x * 3 + 0] / 255.0f - mean[2]) * inv_std[2];
            }
        }

        int64_t dims[4] = {1, 3, dst_h, dst_w};
        OrtValue* input_tensor = nullptr;
        check(api_->CreateTensorWithDataAsOrtValue(
            mem_info_, input_data.data(), input_data.size() * sizeof(float),
            dims, 4, ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT, &input_tensor));

        const char* in_names[] = {det_in_.c_str()};
        const char* out_names[] = {det_out_.c_str()};
        OrtValue* output_tensor = nullptr;
        OrtStatus* st = api_->Run(det_session_, nullptr, in_names, &input_tensor, 1, out_names, 1, &output_tensor);
        api_->ReleaseValue(input_tensor);
        check(st);

        float* out_data = nullptr;
        check(api_->GetTensorMutableData(output_tensor, reinterpret_cast<void**>(&out_data)));
        cv::Mat prob(dst_h, dst_w, CV_32FC1, out_data);
        auto boxes = dbnet_extract_line_boxes(prob, target_w, target_h);
        api_->ReleaseValue(output_tensor);
        return boxes;
    }

    TextLine run_rec(const cv::Mat& bgr_line, const PixelROI& line_roi) {
        constexpr int kRecH = 48;
        const double ratio = static_cast<double>(kRecH) / std::max(1, bgr_line.rows);
        const int scaled_w = std::max(1, static_cast<int>(std::ceil(bgr_line.cols * ratio)));
        const int padded_w = bucket_rec_width(scaled_w);

        cv::Mat resized;
        cv::resize(bgr_line, resized, cv::Size(scaled_w, kRecH));
        cv::Mat canvas(kRecH, padded_w, CV_8UC3, cv::Scalar(0, 0, 0));
        resized.copyTo(canvas(cv::Rect(0, 0, scaled_w, kRecH)));

        const int plane = kRecH * padded_w;
        std::vector<float> input_data(static_cast<size_t>(3) * plane, 0.0f);
        for (int y = 0; y < kRecH; ++y) {
            const uint8_t* row = canvas.ptr<uint8_t>(y);
            for (int x = 0; x < scaled_w; ++x) {
                const int idx = y * padded_w + x;
                input_data[idx] = (row[x * 3 + 0] / 255.0f - 0.5f) / 0.5f;
                input_data[plane + idx] = (row[x * 3 + 1] / 255.0f - 0.5f) / 0.5f;
                input_data[2 * plane + idx] = (row[x * 3 + 2] / 255.0f - 0.5f) / 0.5f;
            }
        }

        int64_t dims[4] = {1, 3, kRecH, padded_w};
        OrtValue* input_tensor = nullptr;
        check(api_->CreateTensorWithDataAsOrtValue(
            mem_info_, input_data.data(), input_data.size() * sizeof(float),
            dims, 4, ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT, &input_tensor));

        const char* in_names[] = {rec_in_.c_str()};
        const char* out_names[] = {rec_out_.c_str()};
        OrtValue* output_tensor = nullptr;
        OrtStatus* st = api_->Run(rec_session_, nullptr, in_names, &input_tensor, 1, out_names, 1, &output_tensor);
        api_->ReleaseValue(input_tensor);
        check(st);

        OrtTensorTypeAndShapeInfo* shape_info = nullptr;
        check(api_->GetTensorTypeAndShape(output_tensor, &shape_info));
        int64_t out_dims[3] = {1, 0, 0};
        size_t ndims = 0;
        check(api_->GetDimensionsCount(shape_info, &ndims));
        if (ndims == 3) {
            check(api_->GetDimensions(shape_info, out_dims, 3));
        }
        api_->ReleaseTensorTypeAndShapeInfo(shape_info);

        float* out_data = nullptr;
        check(api_->GetTensorMutableData(output_tensor, reinterpret_cast<void**>(&out_data)));
        TextLine line;
        if (ndims == 3 && out_dims[1] > 0 && out_dims[2] > 0) {
            line = ctc_decode_with_boxes(
                out_data,
                static_cast<int>(out_dims[1]),
                static_cast<int>(out_dims[2]),
                dict_,
                line_roi,
                scaled_w,
                padded_w,
                false
            );
        }
        api_->ReleaseValue(output_tensor);
        return line;
    }

    void release_sessions() {
        if (det_session_ && api_) { api_->ReleaseSession(det_session_); det_session_ = nullptr; }
        if (rec_session_ && api_) { api_->ReleaseSession(rec_session_); rec_session_ = nullptr; }
    }

    void cleanup() {
        release_sessions();
        if (mem_info_ && api_) { api_->ReleaseMemoryInfo(mem_info_); mem_info_ = nullptr; }
        if (env_ && api_) { api_->ReleaseEnv(env_); env_ = nullptr; }
        if (lib_) { close_shared_lib(lib_); lib_ = nullptr; }
    }

    LibHandle lib_ = nullptr;
    const OrtApi* api_ = nullptr;
    OrtEnv* env_ = nullptr;
    OrtMemoryInfo* mem_info_ = nullptr;
    OrtSession* det_session_ = nullptr;
    OrtSession* rec_session_ = nullptr;
    std::string det_in_, det_out_, rec_in_, rec_out_;
    std::string ep_name_ = "cpu";
    std::vector<std::string> dict_;
};

}  // namespace

std::unique_ptr<OcrEngine> create_ppocr_engine(
    const std::string& ocr_dir,
    ComputeDevice device
) {
    return std::make_unique<PpocrOrtEngine>(path_from_utf8(ocr_dir), device);
}

}  // namespace spc
