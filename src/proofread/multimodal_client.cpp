// SPDX-License-Identifier: AGPL-3.0-or-later
#include "proofread/multimodal_client.hpp"
#include "proofread/sheet_composer.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <curl/curl.h>
#include <iostream>
#include <mutex>
#include <set>
#include <sstream>
#include <stdexcept>
#include <thread>

namespace spc {
namespace {

constexpr const char* kSystemPrompt =
    "You are an exact subtitle OCR proofreader. "
    "The attached image shows numbered horizontal subtitle crops labeled [#01], [#02], ... on the left margin. "
    "For each item in the provided JSON list, FIRST read the actual characters directly from the corresponding "
    "image row, THEN fix any OCR misreadings, dropped characters, or punctuation errors in `draft`. "
    "NEVER translate, paraphrase, summarize, or invent text. Keep the original language verbatim. "
    "Return strictly JSON matching: {\"items\": [{\"id\": 1, \"text\": \"...\"}]}.";

size_t curl_write_cb(void* ptr, size_t size, size_t nmemb, void* userdata) {
    auto* buf = static_cast<std::string*>(userdata);
    buf->append(static_cast<const char*>(ptr), size * nmemb);
    return size * nmemb;
}

size_t curl_header_cb(char* buffer, size_t size, size_t nitems, void* userdata) {
    const size_t total = size * nitems;
    auto* retry_after = static_cast<int*>(userdata);
    std::string hdr(buffer, total);
    std::string lower = hdr;
    std::transform(lower.begin(), lower.end(), lower.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    if (lower.rfind("retry-after:", 0) == 0) {
        try {
            int val = std::stoi(hdr.substr(12));
            if (val > 0 && val < 300) *retry_after = val;
        } catch (...) {
        }
    }
    return total;
}

std::string strip_code_fence(const std::string& raw) {
    size_t start = raw.find_first_not_of(" \t\r\n");
    if (start == std::string::npos) return raw;
    std::string s = raw.substr(start);
    if (s.rfind("```", 0) == 0) {
        const size_t nl = s.find('\n');
        if (nl != std::string::npos) s = s.substr(nl + 1);
        const size_t end_fence = s.rfind("```");
        if (end_fence != std::string::npos) s = s.substr(0, end_fence);
    }
    return s;
}

struct HttpResult {
    long code = 0;
    int retry_after_sec = 0;
    std::string body;
    std::string error;
};

HttpResult http_post_json(
    const std::string& url,
    const std::vector<std::string>& headers,
    const std::string& json_body,
    int timeout_sec
) {
    HttpResult res;
    CURL* curl = curl_easy_init();
    if (!curl) {
        res.error = "curl_easy_init failed";
        return res;
    }
    struct curl_slist* hlist = nullptr;
    hlist = curl_slist_append(hlist, "Content-Type: application/json");
    for (const auto& h : headers) hlist = curl_slist_append(hlist, h.c_str());

    curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, hlist);
    curl_easy_setopt(curl, CURLOPT_POSTFIELDS, json_body.c_str());
    curl_easy_setopt(curl, CURLOPT_POSTFIELDSIZE, static_cast<long>(json_body.size()));
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, static_cast<long>(timeout_sec));
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 15L);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, curl_write_cb);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &res.body);
    curl_easy_setopt(curl, CURLOPT_HEADERFUNCTION, curl_header_cb);
    curl_easy_setopt(curl, CURLOPT_HEADERDATA, &res.retry_after_sec);

    CURLcode rc = curl_easy_perform(curl);
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &res.code);
    if (rc != CURLE_OK) {
        res.error = curl_easy_strerror(rc);
    }
    curl_slist_free_all(hlist);
    curl_easy_cleanup(curl);
    return res;
}

std::string build_user_text(const std::vector<ProofreadItem>& items) {
    nlohmann::json arr = nlohmann::json::array();
    for (const auto& it : items) {
        arr.push_back({{"id", it.id}, {"draft", it.draft}});
    }
    return "Proofread these subtitle lines strictly against the attached image:\n" + arr.dump();
}

}  // namespace

std::string base64_encode(const uint8_t* data, size_t len) {
    static constexpr char kTable[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    out.reserve(((len + 2) / 3) * 4);
    for (size_t i = 0; i < len; i += 3) {
        const uint32_t b0 = data[i];
        const uint32_t b1 = (i + 1 < len) ? data[i + 1] : 0;
        const uint32_t b2 = (i + 2 < len) ? data[i + 2] : 0;
        const uint32_t triple = (b0 << 16) | (b1 << 8) | b2;
        out.push_back(kTable[(triple >> 18) & 0x3F]);
        out.push_back(kTable[(triple >> 12) & 0x3F]);
        out.push_back((i + 1 < len) ? kTable[(triple >> 6) & 0x3F] : '=');
        out.push_back((i + 2 < len) ? kTable[triple & 0x3F] : '=');
    }
    return out;
}

nlohmann::json build_openai_request_json(
    const LlmConfig& cfg,
    const std::string& image_base64,
    const std::vector<ProofreadItem>& items
) {
    return {
        {"model", cfg.model},
        {"temperature", 0.0},
        {"response_format", {{"type", "json_object"}}},
        {"messages", nlohmann::json::array({
            {{"role", "system"}, {"content", kSystemPrompt}},
            {{"role", "user"}, {"content", nlohmann::json::array({
                {{"type", "text"}, {"text", build_user_text(items)}},
                {{"type", "image_url"}, {"image_url", {{"url", "data:image/jpeg;base64," + image_base64}}}}
            })}}
        })}
    };
}

nlohmann::json build_gemini_request_json(
    const std::string& image_base64,
    const std::vector<ProofreadItem>& items
) {
    return {
        {"systemInstruction", {
            {"parts", nlohmann::json::array({{{"text", kSystemPrompt}}})}
        }},
        {"contents", nlohmann::json::array({
            {
                {"role", "user"},
                {"parts", nlohmann::json::array({
                    {{"text", build_user_text(items)}},
                    {{"inline_data", {{"mime_type", "image/jpeg"}, {"data", image_base64}}}}
                })}
            }
        })},
        {"generationConfig", {
            {"temperature", 0.0},
            {"responseMimeType", "application/json"}
        }}
    };
}

std::map<int, std::string> parse_proofread_response(
    const std::string& provider,
    const std::string& response_body,
    const std::vector<int>& allowed_ids
) {
    std::set<int> allowed(allowed_ids.begin(), allowed_ids.end());
    nlohmann::json root = nlohmann::json::parse(response_body);

    std::string content;
    if (provider == "gemini") {
        content = root.at("candidates").at(0).at("content").at("parts").at(0).at("text").get<std::string>();
    } else {
        content = root.at("choices").at(0).at("message").at("content").get<std::string>();
    }

    nlohmann::json payload = nlohmann::json::parse(strip_code_fence(content));
    const auto& items = payload.at("items");
    if (!items.is_array()) {
        throw std::runtime_error("Proofread response 'items' is not an array");
    }

    std::map<int, std::string> out;
    for (const auto& entry : items) {
        if (!entry.contains("id") || !entry.contains("text")) continue;
        if (!entry["id"].is_number_integer() || !entry["text"].is_string()) continue;
        const int id = entry["id"].get<int>();
        if (!allowed.count(id)) continue;
        out[id] = entry["text"].get<std::string>();
    }
    return out;
}

ProofreadSummary proofread_cues(std::vector<SubtitleCue>& cues, const LlmConfig& cfg) {
    ProofreadSummary summary;
    std::vector<size_t> selected;
    for (size_t i = 0; i < cues.size(); ++i) {
        if (cues[i].anchor_jpeg.empty()) continue;
        if (cfg.scope == ProofreadScope::LowConf && !cues[i].low_confidence) continue;
        selected.push_back(i);
    }
    summary.requested_cues = static_cast<int>(selected.size());
    if (selected.empty()) return summary;

    struct Batch {
        std::vector<size_t> cue_positions;
    };
    std::vector<Batch> batches;
    for (size_t off = 0; off < selected.size(); off += static_cast<size_t>(cfg.batch_size)) {
        const size_t end = std::min(selected.size(), off + static_cast<size_t>(cfg.batch_size));
        batches.push_back(Batch{{selected.begin() + off, selected.begin() + end}});
    }
    summary.total_batches = static_cast<int>(batches.size());

    std::atomic<size_t> next_batch{0};
    std::mutex mu;
    int updated_total = 0;
    int failed_total = 0;

    auto worker = [&]() {
        while (true) {
            const size_t bi = next_batch.fetch_add(1);
            if (bi >= batches.size()) break;
            const auto& batch = batches[bi];

            std::vector<std::pair<int, std::vector<uint8_t>>> crops;
            std::vector<ProofreadItem> items;
            std::vector<int> allowed_ids;
            for (size_t k = 0; k < batch.cue_positions.size(); ++k) {
                const int local_id = static_cast<int>(k + 1);
                const auto& cue = cues[batch.cue_positions[k]];
                crops.emplace_back(local_id, cue.anchor_jpeg);
                items.push_back({local_id, cue.text});
                allowed_ids.push_back(local_id);
            }

            std::vector<uint8_t> sheet_jpeg;
            try {
                sheet_jpeg = compose_reference_sheet_jpeg(crops);
            } catch (const std::exception& e) {
                std::lock_guard<std::mutex> lk(mu);
                std::cerr << "[subpipecli] proofread batch " << (bi + 1)
                          << " sheet compose failed: " << e.what() << " (keeping local OCR)\n";
                ++failed_total;
                continue;
            }

            const std::string b64 = base64_encode(sheet_jpeg.data(), sheet_jpeg.size());
            std::string url;
            std::vector<std::string> headers;
            std::string body;
            if (cfg.provider == "gemini") {
                url = cfg.base_url + "/models/" + cfg.model + ":generateContent";
                headers.push_back("x-goog-api-key: " + cfg.api_key);
                body = build_gemini_request_json(b64, items).dump();
            } else {
                url = cfg.base_url + "/chat/completions";
                headers.push_back("Authorization: Bearer " + cfg.api_key);
                body = build_openai_request_json(cfg, b64, items).dump();
            }

            bool ok = false;
            std::map<int, std::string> corrections;
            for (int attempt = 0; attempt < 3 && !ok; ++attempt) {
                HttpResult http = http_post_json(url, headers, body, cfg.timeout_sec);
                if (http.code == 200 && http.error.empty()) {
                    try {
                        corrections = parse_proofread_response(cfg.provider, http.body, allowed_ids);
                        ok = true;
                        break;
                    } catch (const std::exception& e) {
                        std::lock_guard<std::mutex> lk(mu);
                        std::cerr << "[subpipecli] proofread batch " << (bi + 1)
                                  << " invalid JSON response: " << e.what() << "\n";
                    }
                } else if (http.code == 429 || http.code >= 500 || !http.error.empty()) {
                    const int wait_s = (http.retry_after_sec > 0) ? http.retry_after_sec : (2 << attempt);
                    if (attempt + 1 < 3) {
                        std::this_thread::sleep_for(std::chrono::seconds(wait_s));
                        continue;
                    }
                }
                break;
            }

            std::lock_guard<std::mutex> lk(mu);
            if (!ok) {
                std::cerr << "[subpipecli] proofread batch " << (bi + 1)
                          << " failed; keeping local OCR results for this batch\n";
                ++failed_total;
                continue;
            }
            for (const auto& [local_id, text] : corrections) {
                if (text.empty()) continue;
                auto& cue = cues[batch.cue_positions[static_cast<size_t>(local_id - 1)]];
                if (text != cue.text) {
                    cue.text = text;
                    ++updated_total;
                }
            }
        }
    };

    const int n_threads = std::max(1, std::min(cfg.concurrency, static_cast<int>(batches.size())));
    std::vector<std::thread> pool;
    pool.reserve(static_cast<size_t>(n_threads));
    for (int t = 0; t < n_threads; ++t) pool.emplace_back(worker);
    for (auto& th : pool) th.join();

    summary.updated_cues = updated_total;
    summary.failed_batches = failed_total;
    return summary;
}

}  // namespace spc
