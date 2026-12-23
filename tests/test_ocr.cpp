// SPDX-License-Identifier: AGPL-3.0-or-later
#include "ocr/ocr_engine.hpp"
#include "ocr/ocr_lang.hpp"
#include "ocr/ppocr_loader.hpp"
#include "ocr/setup_ocr.hpp"

#undef NDEBUG
#include <cassert>
#include <iostream>
#include <opencv2/imgproc.hpp>
#include <vector>

using namespace spc;

static void test_width_bucketing() {
    assert(bucket_rec_width(10) == 160);
    assert(bucket_rec_width(160) == 160);
    assert(bucket_rec_width(161) == 320);
    assert(bucket_rec_width(500) == 640);
    assert(bucket_rec_width(1200) == 1280);
    assert(bucket_rec_width(1950) == 1984);
    std::cout << "[PASS] width_bucketing\n";
}

static void test_ctc_decode_with_char_boxes() {
    // Dict: ["A", "B", "C", " "] -> CTC indices: 0=blank, 1="A", 2="B", 3="C", 4=" "
    std::vector<std::string> dict = {"A", "B", "C", " "};
    constexpr int T = 10;
    constexpr int V = 5;
    std::vector<float> probs(T * V, 0.0f);
    auto set = [&](int t, int idx, float p) { probs[t * V + idx] = p; };

    // Emit: blank, A, A, blank, B, blank, C, C, C, blank
    set(0, 0, 0.99f);
    set(1, 1, 0.95f);
    set(2, 1, 0.92f);
    set(3, 0, 0.99f);
    set(4, 2, 0.90f);
    set(5, 0, 0.99f);
    set(6, 3, 0.96f);
    set(7, 3, 0.94f);
    set(8, 3, 0.93f);
    set(9, 0, 0.99f);

    PixelROI line_roi{100, 50, 300, 100};  // width 200
    TextLine line = ctc_decode_with_boxes(probs.data(), T, V, dict, line_roi, 320, 320, false);
    assert(line.text == "ABC");
    assert(line.confidence > 0.9f);
    assert(line.char_boxes.size() == 3);
    assert(line.char_boxes[0].text == "A");
    assert(line.char_boxes[1].text == "B");
    assert(line.char_boxes[2].text == "C");
    // Monotonic non-overlapping horizontal spans along line_roi.
    assert(line.char_boxes[0].bounds.x1 < line.char_boxes[1].bounds.x1);
    assert(line.char_boxes[1].bounds.x2 <= line.char_boxes[2].bounds.x1);
    assert(line.char_boxes[0].bounds.y1 == 50 && line.char_boxes[0].bounds.y2 == 100);
    std::cout << "[PASS] ctc_decode_with_char_boxes\n";
}

static void test_dbnet_postprocess() {
    cv::Mat prob(128, 512, CV_32FC1, cv::Scalar(0.0f));
    cv::rectangle(prob, cv::Rect(80, 40, 200, 36), cv::Scalar(0.95f), cv::FILLED);
    auto boxes = dbnet_extract_line_boxes(prob, 1024, 256);
    assert(boxes.size() == 1);
    assert(boxes[0].x1 < 160 && boxes[0].x2 > 560);
    assert(boxes[0].y1 < 80 && boxes[0].y2 > 152);
    std::cout << "[PASS] dbnet_postprocess\n";
}

static void test_language_parsing_and_alignment() {
    auto a = parse_languages("ja,en");
    auto b = parse_languages("en,ja");
    assert(join_language_codes(a) == "ja,en");
    assert(join_language_codes(b) == "en,ja");

    // Deduplicate while keeping first-seen priority order, and normalize aliases.
    auto dedup = parse_languages("ch, japan, en-US, ja-JP");
    assert(join_language_codes(dedup) == "zh-Hans,ja,en");

    auto vision_tags = resolve_vision_languages(parse_languages("ja,en"));
    assert(vision_tags.size() == 2 && vision_tags[0] == "ja-JP" && vision_tags[1] == "en-US");

    // PP-OCRv6 accepts CJK+Latin 50-language members and rejects non-member scripts.
    validate_ppocr_v6_languages(parse_languages("ja,en,zh-Hans,fr,hu"));
    for (const char* non_ppocr : {"ko", "ru", "ar"}) {
        bool rejected = false;
        try {
            validate_ppocr_v6_languages(parse_languages(non_ppocr));
        } catch (const std::invalid_argument&) {
            rejected = true;
        }
        assert(rejected);
    }

    // Empty and unknown inputs must fail.
    for (const char* bad : {"", "   ", "ja,,en", "xx-unknown"}) {
        bool rejected = false;
        try {
            (void)parse_languages(bad);
        } catch (const std::invalid_argument&) {
            rejected = true;
        }
        assert(rejected);
    }

    // Factory must reject empty language configuration.
    bool empty_rejected = false;
    try {
        (void)create_ocr_engine(OcrOptions{OcrBackendMode::Auto, ComputeDevice::Auto, "", {}, true});
    } catch (const std::invalid_argument&) {
        empty_rejected = true;
    }
    assert(empty_rejected);

    std::string help = format_supported_languages_help();
    assert(help.find("ja") != std::string::npos && help.find("zh-Hans") != std::string::npos && help.find("ko") != std::string::npos);
    std::cout << "[PASS] language_parsing_and_alignment\n";
}

static void test_vision_backend_macos() {
#if defined(__APPLE__) && defined(__aarch64__)
    cv::Mat img(120, 640, CV_8UC3, cv::Scalar(0, 0, 0));
    cv::putText(img, "HELLO WORLD", cv::Point(80, 80),
                cv::FONT_HERSHEY_SIMPLEX, 2.0, cv::Scalar(255, 255, 255), 4, cv::LINE_AA);
    auto engine = create_ocr_engine(OcrOptions{OcrBackendMode::Auto, ComputeDevice::Auto, "", {"en"}, true});
    assert(engine->name() == "apple_vision");
    auto lines = engine->locate(img, img.cols, img.rows);
    assert(!lines.empty());
    assert(lines[0].text.find("HELLO") != std::string::npos);
    assert(lines[0].char_boxes.size() >= 5);
    std::cout << "[PASS] vision_backend_macos (text=\"" << lines[0].text
              << "\", chars=" << lines[0].char_boxes.size() << ")\n";
#endif
}

static void test_extract_character_dict_from_yaml() {
    // PyYAML same-indent sequence style (as emitted by PaddleX inference.yml)
    const std::string yaml_same_indent =
        "Global:\n"
        "  model_name: PP-OCRv6_small_rec\n"
        "PostProcess:\n"
        "  name: CTCLabelDecode\n"
        "  character_dict:\n"
        "  - ' '\n"
        "  - ''''\n"
        "  - ':'\n"
        "  - '#'\n"
        "  - \"\\\\\"\n"
        "  - \"\\\"\"\n"
        "  - \"\\u3042\"\n"
        "  - 啊\n"
        "  - A\n"
        "  use_space_char: true\n";
    std::vector<std::string> tokens;
    assert(extract_character_dict_from_yaml(yaml_same_indent, tokens));
    assert(tokens.size() == 9);
    assert(tokens[0] == " ");
    assert(tokens[1] == "'");
    assert(tokens[2] == ":");
    assert(tokens[3] == "#");
    assert(tokens[4] == "\\");
    assert(tokens[5] == "\"");
    assert(tokens[6] == "\xE3\x81\x82");  // U+3042 'あ'
    assert(tokens[7] == "啊");
    assert(tokens[8] == "A");

    // Deeper-indented YAML sequence style with CRLF line endings
    const std::string yaml_indented =
        "PostProcess:\r\n"
        "  character_dict:\r\n"
        "    - '0'\r\n"
        "    - '1'\r\n"
        "OtherKey: value\r\n";
    assert(extract_character_dict_from_yaml(yaml_indented, tokens));
    assert(tokens.size() == 2 && tokens[0] == "0" && tokens[1] == "1");

    // Missing character_dict returns false
    assert(!extract_character_dict_from_yaml("PostProcess:\n  name: CTCLabelDecode\n", tokens));
    assert(tokens.empty());
    std::cout << "[PASS] extract_character_dict_from_yaml\n";
}

int main() {
    test_width_bucketing();
    test_ctc_decode_with_char_boxes();
    test_dbnet_postprocess();
    test_language_parsing_and_alignment();
    test_vision_backend_macos();
    test_extract_character_dict_from_yaml();
    std::cout << "All OCR tests passed.\n";
    return 0;
}
