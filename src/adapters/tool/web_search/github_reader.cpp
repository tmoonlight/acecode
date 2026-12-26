#include "github_reader.hpp"

#include "html_utils.hpp"
#include "utils/encoding.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <chrono>
#include <regex>
#include <string>

namespace acecode::web_search {
namespace {

using Json = nlohmann::json;
using Clock = std::chrono::steady_clock;

std::string field(const Json& object, const char* key, std::size_t limit) {
    auto it = object.find(key);
    return it != object.end() && it->is_string()
        ? truncate_with_ellipsis(it->get_ref<const std::string&>(), limit) : std::string{};
}

bool maintainer(const Json& comment) {
    const auto role = field(comment, "author_association", 16);
    return role == "OWNER" || role == "MEMBER" || role == "COLLABORATOR";
}

// Newest first within each group. Reserve space for replies even on long issues.
std::string excerpts(const Json& replies, std::size_t total) {
    std::string text;
    std::size_t shown = 0;
    for (bool preferred : {true, false}) {
        for (auto it = replies.rbegin(); it != replies.rend() && shown < 3; ++it) {
            if (maintainer(*it) != preferred) continue;
            const auto body = field(*it, "body", 440);
            if (body.empty()) continue;
            const auto user = it->find("user");
            const auto author = user == it->end() ? "" : field(*user, "login", 40);
            text += "\n@" + author;
            if (preferred) text += " (" + field(*it, "author_association", 16) + ")";
            const auto id = it->find("id");
            if (id != it->end() && id->is_number_unsigned()) text += " #issuecomment-" + id->dump();
            text += "\n" + body;
            ++shown;
        }
    }
    return "\nComments " + std::to_string(shown) + "/" + std::to_string(total) + text;
}

} // namespace

std::optional<FetchedPage> read_github_page(const std::string& url, int timeout_ms,
                                            const std::atomic<bool>* abort, const GitHubGet& get) {
    static const std::regex route(
        R"(^https?://(?:www\.)?github\.com/([a-z0-9-]{1,39})/([a-z0-9_.-]{1,100})(?:/(issues|pull)/([1-9][0-9]{0,9}))?/?$)",
        std::regex::icase);
    const auto path = url.substr(0, url.find_first_of("?#"));
    std::smatch match;
    if (!std::regex_match(path, match, route) || match[2].str().find_first_not_of('.') == std::string::npos) {
        return std::nullopt;
    }
    const std::string repo = match[1].str() + "/" + match[2].str();
    const std::string base = "https://api.github.com/repos/" + repo;
    const bool discussion = match[4].matched;
    const auto endpoint = discussion ? base + "/issues/" + match[4].str() : base;
    const auto deadline = Clock::now() + std::chrono::milliseconds(timeout_ms);
    auto request = [&](const std::string& target, bool raw = false) {
        const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - Clock::now());
        if (abort && abort->load()) return PageResponse{{}, {}, "aborted"};
        if (left.count() <= 0) return PageResponse{{}, {}, "timeout"};
        return get(target, raw ? "application/vnd.github.raw+json" : "application/vnd.github+json",
                   static_cast<int>(left.count()), abort);
    };

    FetchedPage page;
    page.url = url;
    page.via = "github";
    page.browser_may_help = false;
    auto response = request(endpoint);
    if (!response.error.empty()) {
        page.error = "GitHub: " + response.error;
        return page;
    }
    const auto info = Json::parse(response.body, nullptr, false);
    if (!info.is_object() || field(info, discussion ? "title" : "full_name", 120).empty()) {
        page.error = "invalid GitHub response";
        return page;
    }

    if (!discussion) {
        page.title = field(info, "full_name", 144);
        page.text = field(info, "description", 240);
        const auto language = field(info, "language", 32);
        if (!language.empty()) page.text += "\nLanguage: " + language;
        const auto stars = info.find("stargazers_count");
        if (stars != info.end() && stars->is_number_unsigned()) page.text += "\nStars: " + stars->dump();
        if (info.contains("license")) {
            const auto license = field(info["license"], "spdx_id", 64);
            if (!license.empty()) page.text += "\nLicense: " + license;
        }
        const auto pushed = field(info, "pushed_at", 24);
        if (!pushed.empty()) page.text += "\nPushed: " + pushed;
        const auto readme = request(base + "/readme", true);
        if (readme.error.empty() && !readme.body.empty() && is_valid_utf8(readme.body)) {
            page.text += "\nREADME\n" + truncate_with_ellipsis(readme.body, kPageTextCodepoints);
        } else {
            page.text += "\nREADME unavailable " + readme.error;
        }
    } else {
        page.title = repo + "#" + match[4].str() + " " + field(info, "title", 120);
        const auto count = info.find("comments");
        const auto total = count != info.end() && count->is_number_unsigned() ? count->get<std::size_t>() : 0;
        page.text = (info.contains("pull_request") ? "PR " : "Issue ") + field(info, "state", 24);
        if (info.contains("user")) page.text += " @" + field(info["user"], "login", 40);
        page.text += "\n" + field(info, "body", total ? 1100 : 2800);
        if (total) {
            // GitHub orders issue comments oldest first. Take a bounded final page.
            const auto last = (total - 1) / 30 + 1;
            const auto comments = request(endpoint + "/comments?per_page=30&page=" + std::to_string(last));
            const auto replies = Json::parse(comments.body, nullptr, false);
            if (comments.error.empty() && replies.is_array() && !replies.empty()) {
                page.text += excerpts(replies, total);
            } else {
                page.text += "\nComments unavailable (" + std::to_string(total) + ") " + comments.error;
            }
        }
    }
    page.text = truncate_with_ellipsis(page.text, kPageTextCodepoints);
    return page;
}

} // namespace acecode::web_search
