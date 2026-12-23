// SPDX-License-Identifier: AGPL-3.0-or-later
#include "proofread/env_loader.hpp"
#include "proofread/multimodal_client.hpp"
#include "proofread/sheet_composer.hpp"

#undef NDEBUG
#include <cassert>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <opencv2/imgcodecs.hpp>
#include <vector>

using namespace spc;

static void test_env_loader() {
    const std::string valid_path = (std::filesystem::temp_directory_path() / "subpipecli_test_valid.env").string();
    {
        std::ofstream out(valid_path);
        out << "# sample comment\n"
            << "export SUBPIPECLI_API_PROVIDER=\"gemini\"\n"
            << "SUBPIPECLI_API_KEY='secret-test-value'\n"
            << "SUBPIPECLI_API_MODEL=gemini-2.5-flash\n"
            << "SUBPIPECLI_API_BATCH_SIZE=8\n"
            << "SUBPIPECLI_API_CONCURRENCY=3\n"
            << "SUBPIPECLI_API_SCOPE=low_conf\n";
    }
    LlmConfig cfg = load_llm_env(valid_path);
    assert(cfg.provider == "gemini");
    assert(cfg.base_url == "https://generativelanguage.googleapis.com/v1beta");
    assert(cfg.api_key == "secret-test-value");
    assert(cfg.model == "gemini-2.5-flash");
    assert(cfg.batch_size == 8);
    assert(cfg.concurrency == 3);
    assert(cfg.scope == ProofreadScope::LowConf);
    std::remove(valid_path.c_str());

    const std::string bad_path = (std::filesystem::temp_directory_path() / "subpipecli_test_missing_key.env").string();
    {
        std::ofstream out(bad_path);
        out << "SUBPIPECLI_API_PROVIDER=openai\n"
            << "SUBPIPECLI_API_MODEL=gpt-4o-mini\n";
    }
    bool threw = false;
    try {
        (void)load_llm_env(bad_path);
    } catch (const std::exception&) {
        threw = true;
    }
    assert(threw);
    std::remove(bad_path.c_str());
    std::cout << "[PASS] env_loader\n";
}

static void test_sheet_composer() {
    cv::Mat crop(60, 640, CV_8UC3, cv::Scalar(16, 16, 16));
    std::vector<uint8_t> jpg;
    const bool encoded = cv::imencode(".jpg", crop, jpg);
    assert(encoded);

    std::vector<std::pair<int, std::vector<uint8_t>>> batch = {
        {1, jpg}, {2, jpg}, {3, jpg}
    };
    auto sheet_bytes = compose_reference_sheet_jpeg(batch, 800, 85);
    assert(!sheet_bytes.empty());
    cv::Mat decoded = cv::imdecode(sheet_bytes, cv::IMREAD_COLOR);
    assert(decoded.cols == 800);
    assert(decoded.rows > 200);
    std::cout << "[PASS] sheet_composer (" << decoded.cols << "x" << decoded.rows << ")\n";
}

static void test_payload_and_response_parsing() {
    LlmConfig cfg;
    cfg.provider = "openai";
    cfg.model = "gpt-test";
    std::vector<ProofreadItem> items = {{1, "HELO"}, {2, "WRLD"}};

    auto oa = build_openai_request_json(cfg, "AAAA", items);
    assert(oa["model"] == "gpt-test");
    assert(oa["messages"].size() == 2);

    auto gm = build_gemini_request_json("AAAA", items);
    assert(gm["generationConfig"]["responseMimeType"] == "application/json");

    // OpenAI response with markdown code fence and an unauthorized ID 99 (must be ignored).
    std::string oa_resp = R"json({
        "choices": [{
            "message": {
                "content": "```json\n{\"items\":[{\"id\":1,\"text\":\"HELLO\"},{\"id\":99,\"text\":\"BAD\"}]}\n```"
            }
        }]
    })json";
    auto oa_map = parse_proofread_response("openai", oa_resp, {1, 2});
    assert(oa_map.size() == 1 && oa_map[1] == "HELLO");

    std::string gm_resp = R"json({
        "candidates": [{
            "content": {
                "parts": [{
                    "text": "{\"items\":[{\"id\":2,\"text\":\"WORLD\"}]}"
                }]
            }
        }]
    })json";
    auto gm_map = parse_proofread_response("gemini", gm_resp, {1, 2});
    assert(gm_map.size() == 1 && gm_map[2] == "WORLD");
    std::cout << "[PASS] payload_and_response_parsing\n";
}

int main() {
    test_env_loader();
    test_sheet_composer();
    test_payload_and_response_parsing();
    std::cout << "All proofread tests passed.\n";
    return 0;
}
