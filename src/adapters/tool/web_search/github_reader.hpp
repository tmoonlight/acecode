#pragma once

#include "page_reader.hpp"
#include "page_transport.hpp"

#include <optional>

namespace acecode::web_search {

using GitHubGet = std::function<PageResponse(const std::string&, const std::string&, int,
                                             const std::atomic<bool>*)>;

// Returns nullopt for links handled by the ordinary page reader.
std::optional<FetchedPage> read_github_page(const std::string& url, int timeout_ms,
                                            const std::atomic<bool>* abort,
                                            const GitHubGet& get = public_get);

} // namespace acecode::web_search
