#include "provider_request_options.hpp"

#include "config/builtin_model_catalog.hpp"
#include "llm/llm_provider.hpp"
#include "utils/sha256.hpp"
#include "utils/text.hpp"
#include "utils/uuid.hpp"
#include "version.hpp"

#include <algorithm>

namespace acecode {
namespace {

bool is_opencode_go_endpoint(const std::string& url) {
    const auto endpoint = normalize_model_endpoint_identity(url);
    return endpoint.rfind("https://opencode.ai/inference/go/", 0) == 0 ||
        endpoint.rfind("https://opencode.ai/zen/go/", 0) == 0;
}

bool has_header(const RequestHeaders& headers, const char* lower_name) {
    return std::any_of(headers.begin(), headers.end(), [lower_name](const auto& header) {
        return utils::ascii_lower(header.first) == lower_name;
    });
}

bool is_acemodel_service_url(const std::string& url) {
    return is_acemodel_request_url(url, "/responses") ||
        is_acemodel_request_url(url, "/chat/completions");
}

// Session ids are plain ASCII; anything else is hashed rather than put into a
// header verbatim.
std::string session_header_value(const std::string& key) {
    const bool printable = key.size() <= 128 &&
        std::all_of(key.begin(), key.end(), [](unsigned char c) { return c > 0x20 && c < 0x7f; });
    return printable ? key : sha256_hex(key);
}

} // namespace

std::optional<RequestHeaders> ProviderRequestOptions::resolve_headers(
    const RequestHeaders& configured, const std::string& url,
    const ChatRequestOptions* call, std::string& error) const {
    auto headers = resolve_request_headers(configured, error);
    if (!headers) return headers;
    const bool acemodel_chat = is_acemodel_service_url(url);
    if ((acemodel_chat || is_acemodel_request_url(url, "/messages")) &&
        !has_header(*headers, "x-ace-client")) {
        headers->emplace(kAceClientHeader, kAceClientName);
    }
    // The ACEModel relay keeps a conversation on one upstream cache identity
    // only when a request says which conversation it belongs to. The body's
    // prompt_cache_key does that on some of its routes, but its key-based
    // Chat Completions route rebuilds the request and drops the field, so the
    // same identity also travels in a header every route reads.
    // X-Session-Id takes precedence over an explicit affinity on the relay.
    if (call && !call->prompt_cache_key.empty() && acemodel_chat &&
        !has_header(*headers, "x-session-id") &&
        !has_header(*headers, "x-session-affinity")) {
        (*headers)["X-Session-Id"] = session_header_value(call->prompt_cache_key);
    }
    if (!opencode_go && !is_opencode_go_endpoint(url)) return headers;

    if (!has_header(*headers, "x-opencode-session")) {
        // The engine's cache key identifies the conversation across turns and resume.
        // Hash it to keep arbitrary caller-supplied bytes out of an HTTP header.
        (*headers)["x-opencode-session"] = call && !call->prompt_cache_key.empty()
            ? sha256_hex(call->prompt_cache_key) : generate_uuid_v7();
    }
    if (!has_header(*headers, "user-agent")) {
        (*headers)["User-Agent"] = "ACECode/" ACECODE_VERSION;
    }
    return headers;
}

void append_sampling_request_fields(nlohmann::json& body,
                                    const ModelSamplingOptions& sampling,
                                    bool supports_min_p) {
    if (sampling.temperature.has_value()) body["temperature"] = *sampling.temperature;
    if (sampling.top_p.has_value()) body["top_p"] = *sampling.top_p;
    if (sampling.top_k.has_value()) body["top_k"] = *sampling.top_k;
    if (supports_min_p && sampling.min_p.has_value()) body["min_p"] = *sampling.min_p;
}

} // namespace acecode
