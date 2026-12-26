#include <gtest/gtest.h>

#include "tool/web_search/github_reader.hpp"
#include "tool/web_search/web_search_tool.hpp"

#include <cstdlib>

using namespace acecode::web_search;

TEST(GitHubReader, ReadsRepoAndBoundsRawMarkdown) {
    int calls = 0;
    auto page = read_github_page("https://github.com/org/lib/?tab=readme#top", 1000, nullptr,
        [&](const std::string& url, const std::string& accept, int ms, auto) {
            EXPECT_GT(ms, 0);
            EXPECT_LE(ms, 1000);
            if (++calls == 1) {
                EXPECT_EQ(url, "https://api.github.com/repos/org/lib");
                return PageResponse{R"({"full_name":"org/lib","language":"C++","stargazers_count":7})"};
            }
            EXPECT_EQ(url, "https://api.github.com/repos/org/lib/readme");
            EXPECT_NE(accept.find("raw"), std::string::npos);
            return PageResponse{"# Library\n    run()\n    run()\n" + std::string(4000, 'a')};
        });
    ASSERT_TRUE(page);
    EXPECT_EQ(calls, 2);
    EXPECT_EQ(page->title, "org/lib");
    EXPECT_NE(page->text.find("Stars: 7"), std::string::npos);
    EXPECT_NE(page->text.find("\n    run()\n    run()"), std::string::npos);
    EXPECT_LE(page->text.size(), kPageTextCodepoints + 3);
}

TEST(GitHubReader, ReadsLatestDiscussionWithMaintainersFirst) {
    for (std::string path : {"issues/42", "pull/42"}) {
        auto page = read_github_page("https://github.com/org/lib/" + path, 1000, nullptr,
            [&](const std::string& url, const auto&, int, auto) {
                if (url == "https://api.github.com/repos/org/lib/issues/42") {
                    return PageResponse{path == "pull/42" ?
                        R"({"title":"hang","state":"closed","comments":34,"pull_request":{}})" :
                        R"({"title":"hang","state":"closed","comments":34})"};
                }
                EXPECT_EQ(url, "https://api.github.com/repos/org/lib/issues/42/comments?per_page=30&page=2");
                return PageResponse{R"([
                    {"id":12,"user":{"login":"owner"},"author_association":"OWNER","body":"Fixed in v1.4"},
                    {"body":"thanks"},{"body":"+1"},{"body":"ok"}])"};
            });
        ASSERT_TRUE(page);
        EXPECT_EQ(page->text.find(path == "pull/42" ? "PR closed" : "Issue closed"), 0u);
        EXPECT_NE(page->text.find("Comments 3/34"), std::string::npos);
        EXPECT_NE(page->text.find("@owner (OWNER) #issuecomment-12\nFixed in v1.4"), std::string::npos);
        EXPECT_EQ(page->text.find("thanks"), std::string::npos);
    }
}

TEST(GitHubReader, SkipsUnsupportedUrlsAndReportsPartialCoverage) {
    int calls = 0;
    const GitHubGet get = [&](const auto&, const auto&, int, auto) {
        if (++calls == 1) return PageResponse{R"({"title":"A","comments":1,"body":"details"})"};
        return PageResponse{{}, {}, "HTTP 429"};
    };
    for (const auto* url : {"https://github.com/org/repo/tree/main", "https://github.com.evil.org/a/b",
                            "https://github.com/a/..", "https://github.com/a/repo/issues/x"}) {
        EXPECT_FALSE(read_github_page(url, 1000, nullptr, get));
    }
    std::atomic<bool> abort{true};
    EXPECT_EQ(read_github_page("https://github.com/org/lib", 1000, &abort, get)->error, "GitHub: aborted");
    EXPECT_EQ(calls, 0);
    auto page = read_github_page("https://github.com/org/lib/issues/7", 1000, nullptr, get);
    ASSERT_TRUE(page);
    EXPECT_NE(page->text.find("details"), std::string::npos);
    EXPECT_NE(page->text.find("Comments unavailable (1) HTTP 429"), std::string::npos);
}

TEST(WebFetchLive, ReadsGitHubAndStaticPage) {
    if (!std::getenv("ACECODE_WEB_FETCH_LIVE")) GTEST_SKIP() << "needs public internet";
    auto tool = create_web_fetch_tool();
    for (const auto& item : {std::pair{"https://example.com/", "Example Domain"},
                             std::pair{"https://github.com/nlohmann/json", "README"},
                             std::pair{"https://github.com/Panniantong/Agent-Reach/issues/336", "Comments "}}) {
        const auto result = tool.execute(nlohmann::json{{"url", item.first}}.dump(), {});
        EXPECT_TRUE(result.success) << result.output;
        EXPECT_NE(result.output.find(item.second), std::string::npos) << result.output.substr(0, 200);
    }
}
