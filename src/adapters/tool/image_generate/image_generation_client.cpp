#include "utils/abandonable_call.hpp"
#include "image_generation_client.hpp"

#include "config/builtin_model_catalog.hpp"
#include "config/config.hpp"
#include "network/proxy_resolver.hpp"
#include "utils/uuid.hpp"

#include <cpr/cpr.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <chrono>
#include <optional>
#include <thread>

namespace acecode::image_generation {

namespace {

// 上游用哪些字眼表示额度/限流。这类失败要和网络失败分开报,否则用户会去
// 排查代理而不是去看余额。
bool looks_like_quota_error(int status_code, const std::string& message) {
    if (status_code == 429) return true;
    if (status_code == 402) return true;
    std::string lowered;
    lowered.reserve(message.size());
    for (unsigned char c : message) {
        lowered.push_back(static_cast<char>(std::tolower(c)));
    }
    return lowered.find("quota") != std::string::npos ||
           lowered.find("rate limit") != std::string::npos ||
           lowered.find("rate_limit") != std::string::npos ||
           lowered.find("insufficient") != std::string::npos ||
           lowered.find("billing") != std::string::npos;
}

// 上游的错误对象形状不统一:有的是 {"error":{"message":...}},有的是
// {"error":"..."},有的干脆只有 message。逐个试。
std::string extract_error_message(const nlohmann::json& body) {
    if (!body.is_object()) return {};
    if (body.contains("error")) {
        const auto& err = body["error"];
        if (err.is_string()) return err.get<std::string>();
        if (err.is_object()) {
            if (err.contains("message") && err["message"].is_string()) {
                return err["message"].get<std::string>();
            }
            return err.dump();
        }
    }
    if (body.contains("message") && body["message"].is_string()) {
        return body["message"].get<std::string>();
    }
    return {};
}

} // namespace

ImageResponse parse_image_response(int status_code,
                                   const std::string& body,
                                   const std::string& transport_error) {
    ImageResponse out;

    if (status_code == 0 || !transport_error.empty()) {
        out.error = transport_error.empty()
                        ? "image request failed before receiving a response"
                        : transport_error;
        return out;
    }

    nlohmann::json parsed;
    bool parsed_ok = false;
    try {
        parsed = nlohmann::json::parse(body);
        parsed_ok = true;
    } catch (const std::exception&) {
        parsed_ok = false;
    }

    if (status_code < 200 || status_code >= 300) {
        std::string message = parsed_ok ? extract_error_message(parsed) : std::string{};
        if (message.empty()) {
            message = "upstream returned HTTP " + std::to_string(status_code);
        }
        out.error = message;
        out.quota_error = looks_like_quota_error(status_code, message);
        return out;
    }

    if (!parsed_ok) {
        out.error = "upstream returned a non-JSON body";
        return out;
    }

    // 2xx 也可能带 error 对象(部分网关这么干)。
    const std::string embedded_error = extract_error_message(parsed);
    if (!embedded_error.empty()) {
        out.error = embedded_error;
        out.quota_error = looks_like_quota_error(status_code, embedded_error);
        return out;
    }

    if (!parsed.contains("data") || !parsed["data"].is_array() ||
        parsed["data"].empty()) {
        out.error = "upstream returned no image data";
        return out;
    }

    const auto& first = parsed["data"][0];
    if (!first.is_object()) {
        out.error = "upstream returned no image data";
        return out;
    }

    std::string b64;
    if (first.contains("b64_json") && first["b64_json"].is_string()) {
        b64 = first["b64_json"].get<std::string>();
    } else if (first.contains("url") && first["url"].is_string()) {
        // response_format=url 时上游实测回的是 data URL 而不是远端链接,
        // 所以这条分支也要能吃下来。
        const std::string url = first["url"].get<std::string>();
        const std::string marker = ";base64,";
        const auto pos = url.find(marker);
        if (url.rfind("data:", 0) == 0 && pos != std::string::npos) {
            b64 = url.substr(pos + marker.size());
            const auto mime_end = url.find(';');
            if (mime_end != std::string::npos && mime_end > 5) {
                out.mime_type = url.substr(5, mime_end - 5);
            }
        } else {
            out.error = "upstream returned a remote image URL, which is not supported";
            return out;
        }
    }

    if (b64.empty()) {
        out.error = "upstream returned no image data";
        return out;
    }

    out.b64_data = std::move(b64);
    if (first.contains("revised_prompt") && first["revised_prompt"].is_string()) {
        out.revised_prompt = first["revised_prompt"].get<std::string>();
    }
    if (first.contains("width") && first["width"].is_number_integer()) {
        out.width = first["width"].get<int>();
    }
    if (first.contains("height") && first["height"].is_number_integer()) {
        out.height = first["height"].get<int>();
    }
    out.ok = true;
    return out;
}

namespace {

using Clock = std::chrono::steady_clock;

ImageResponse cancelled() {
    ImageResponse out;
    out.aborted = true;
    out.error = "image transfer cancelled";
    return out;
}

std::string transport_error(const cpr::Response& response) {
    if (response.error.code == cpr::ErrorCode::OK) return {};
    return response.error.message.empty() ? "image transfer interrupted" : response.error.message;
}

cpr::Response submit(const ImageRequest& request, const std::string& operation,
                     const network::ProxyOptions& proxy) {
    const bool edit = !request.reference_image_paths.empty();
    const cpr::Url url{request.base_url + (edit ? "/images/edits" : "/images/generations")};
    cpr::Header headers{{"Authorization", "Bearer " + request.api_key},
                        {"Idempotency-Key", operation}, {"X-Ace-Image-Recovery", "1"}};
    add_acemodel_client_marker(headers, request.base_url);
    // A 307/308 must not replay a billable upload.
    if (!edit) {
        headers["Content-Type"] = "application/json";
        const nlohmann::json payload{{"model", request.model}, {"prompt", request.prompt}};
        return cpr::Post(url, headers, cpr::Body{payload.dump()}, cpr::Redirect{false},
                         network::build_ssl_options(proxy), proxy.proxies, proxy.auth,
                         cpr::Timeout{request.timeout_ms});
    }
    cpr::Multipart form{{"model", request.model}, {"prompt", request.prompt}};
    for (const auto& path : request.reference_image_paths) {
        form.parts.emplace_back("image", cpr::File{path});
    }
    return cpr::Post(url, headers, form, cpr::Redirect{false},
                     network::build_ssl_options(proxy), proxy.proxies, proxy.auth,
                     cpr::Timeout{request.timeout_ms});
}

bool is_cancelled(const std::atomic<bool>* flag) {
    return flag && flag->load();
}

bool wait_before_retry(int attempt, const std::atomic<bool>* flag) {
    for (int i = 0; i < 10 * attempt; ++i) {
        if (is_cancelled(flag)) return false;
        std::this_thread::sleep_for(std::chrono::milliseconds(25));
    }
    return !is_cancelled(flag);
}

// The response may stop after the headers. Keep only contiguous bytes for the
// same operation. A server ignoring Range returns 200 and replaces the prefix.
ImageResponse download(const ImageRequest& request, const std::string& operation,
                       const std::atomic<bool>* flag, Clock::time_point deadline) {
    ImageResponse out;
    if (operation.size() != 36 ||
        operation.find_first_not_of("0123456789abcdef-") != std::string::npos) {
        out.error = "invalid image operation ID";
        out.delivery_uncertain = true;
        return out;
    }
    const auto url = request.base_url + "/images/results/" + operation;
    const auto proxy = network::proxy_options_for(url);
    std::string bytes;
    constexpr int attempts = 3;
    for (int attempt = 0; attempt < attempts; ++attempt) {
        if (!wait_before_retry(attempt, flag)) return cancelled();
        const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(
            deadline - Clock::now());
        if (remaining.count() <= 0) {
            out.error = "image download timed out";
            break;
        }
        cpr::Header headers{{"Authorization", "Bearer " + request.api_key},
                            {"Accept-Encoding", "identity"}};
        add_acemodel_client_marker(headers, request.base_url);
        if (!bytes.empty()) headers["Range"] = "bytes=" + std::to_string(bytes.size()) + "-";
        // Leave time for a resume even if the first connection never finishes.
        const auto timeout = (std::max)(1, static_cast<int>(remaining.count()) /
                                              (attempt + 1 == attempts ? 1 : 2));
        auto response = run_abandonable<cpr::Response>([url, headers, proxy, timeout] {
            return cpr::Get(cpr::Url{url}, headers, cpr::Redirect{false},
                            network::build_ssl_options(proxy), proxy.proxies, proxy.auth,
                            cpr::LowSpeed{1, std::chrono::seconds(60)}, cpr::Timeout{timeout});
        }, flag);
        if (!response) return cancelled();
        const auto status = static_cast<int>(response->status_code);
        const auto error = transport_error(*response);
        if (status == 200) {
            bytes = std::move(response->text);
        } else if (status == 206 && !bytes.empty() &&
                   response->header["Content-Range"].rfind(
                       "bytes " + std::to_string(bytes.size()) + "-", 0) == 0) {
            bytes += response->text;
        } else {
            out.error = !error.empty() ? error : "image download HTTP " + std::to_string(status);
            out.quota_error = status == 402 || status == 429;
            if (status == 0 || status == 408 || status >= 500) continue;
            break;
        }
        if (!error.empty()) {
            out.error = error;
            continue;
        }
        out = parse_image_response(200, bytes, {});
        if (out.ok || out.quota_error) break;
        bytes.clear();
    }
    out.download_id = operation;
    out.delivery_uncertain = !out.ok;
    return out;
}

} // namespace

ImageResponse execute_image_request(const ImageRequest& request,
                                    const std::atomic<bool>* abort_flag) {
    if (is_cancelled(abort_flag)) return cancelled();
    const auto deadline = Clock::now() + std::chrono::milliseconds(request.timeout_ms);
    if (!request.download_id.empty()) {
        return download(request, request.download_id, abort_flag, deadline);
    }

    const std::string operation = generate_uuid_v7();
    const auto url = request.base_url +
        (request.reference_image_paths.empty() ? "/images/generations" : "/images/edits");
    auto proxy = network::proxy_options_for(url);
    auto response = run_abandonable<cpr::Response>(
        [request, operation, proxy = std::move(proxy)] { return submit(request, operation, proxy); },
        abort_flag);
    if (!response || is_cancelled(abort_flag)) return cancelled();

    const auto status = static_cast<int>(response->status_code);
    const auto error = transport_error(*response);
    const bool accepted = status >= 200 && status < 300;
    // The only permitted recovery target is our own operation under the
    // configured endpoint. Never follow an upstream-supplied download URL.
    if (accepted && response->text.size() <= 1024) {
        const auto body = nlohmann::json::parse(response->text, nullptr, false);
        if (body.is_object() && body.contains("image_result_id")) {
            if (body["image_result_id"] == operation) {
                return download(request, operation, abort_flag, deadline);
            }
            ImageResponse mismatch;
            mismatch.delivery_uncertain = true;
            mismatch.error = "image receipt does not match this request";
            return mismatch;
        }
    }

    auto out = parse_image_response(status, response->text, error);
    if (out.ok || out.quota_error) return out;
    out.delivery_uncertain = accepted || status == 0 || status == 408 || status >= 500;
    const bool first_party = request.base_url == constants::ACEMODEL_API_BASE_URL ||
                             request.base_url == DesktopCatalog::endpoint;
    if (first_party && out.delivery_uncertain) {
        auto recovered = download(request, operation, abort_flag, deadline);
        if (recovered.ok || recovered.aborted || recovered.quota_error) return recovered;
        out.download_id = operation;
    }
    return out;
}

} // namespace acecode::image_generation
