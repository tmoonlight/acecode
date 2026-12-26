#pragma once

#include <atomic>
#include <string>

namespace acecode::web_search {

struct PageResponse {
    std::string body;
    std::string content_type;
    std::string error;
    bool browser_may_help = false;
};

// Per-hop URL checks, no site credentials, bounded response and total time.
PageResponse public_get(const std::string& url, const std::string& accept, int timeout_ms,
                        const std::atomic<bool>* abort);

} // namespace acecode::web_search
