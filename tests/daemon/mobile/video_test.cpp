#ifdef ACECODE_ENABLE_MOBILE_REMOTE
// 手机上看视频:电脑说清有哪些清晰度,要哪一档就压哪一档,没人要了就停。
#include "daemon/mobile/video_shelf.hpp"
#include "test_support/daemon/mobile_local_host.hpp"
#include "utils/paths.hpp"
#include "utils/utf8_path.hpp"
#include <fstream>
#include <iostream>

namespace acecode::daemon {
namespace {
// 一个假的编码器:60 秒的 1080p,按进度慢慢写,名字里带 broken 的压不出来。
std::atomic<int> shrunk{0}, given_up{0};
std::optional<VideoFacts> probe_fake(const std::string& path) {
    if (path.find("notes") != std::string::npos) return std::nullopt;
    return VideoFacts{60, 1920, 1080};
}
bool shrink_fake(const std::string& from, const std::string& to, const VideoShape& shape, VideoWork& work, std::string& error) {
    if (from.find("broken") != std::string::npos) { error = "broken"; return false; }
    for (int i = 1; i <= 10; ++i) {
        if (!work.wanted()) { ++given_up; return false; }
        work.done = i / 10.0;
        std::this_thread::sleep_for(20ms);
    }
    std::ofstream(path_from_utf8(to)) << shape.width << "x" << shape.height << " " << shape.video_bits;
    ++shrunk;
    return true;
}
std::string read(const std::string& path) {
    std::ifstream in(path_from_utf8(path), std::ios::binary);
    return {std::istreambuf_iterator<char>(in), {}};
}
std::vector<std::string> ids(const Json& info) {
    std::vector<std::string> out;
    for (const auto& level : info.at("levels")) out.push_back(text(level, "id"));
    return out;
}

class MobileVideo : public testing::Test {
protected:
    acecode_test::MemoryTestHome home{"mobile-video"};
    std::string film(const std::string& name, size_t size) {
        const auto path = home.root() / name;
        std::ofstream(path, std::ios::binary) << std::string(size, 'v');
        return path.string();
    }
    static Json wait(VideoShelf& shelf, const std::string& path, const std::string& level) {
        Json answer;
        for (int i = 0; i < 1500; ++i) {
            answer = shelf.level(path, level);
            if (text(answer, "state") != "working") break;
            std::this_thread::sleep_for(20ms);
        }
        return answer;
    }
    void SetUp() override { shrunk = given_up = 0; }
};

// 触发场景:手机问一段 60 秒、码率各不相同的 1080p 视频有哪些清晰度;再问一个不是视频的文件。
// 期望行为:只列比原文件省得多的档位;手机自己放不了的格式(foreign)则每一档都列;读不懂的文件回 unavailable。
TEST_F(MobileVideo, OffersWhatIsWorthHaving) {
    VideoShelf shelf({{"fake", probe_fake, shrink_fake}});
    EXPECT_EQ(ids(shelf.info(film("large.mp4", 30'000'000), false)), (std::vector<std::string>{"720", "540", "360"}));
    EXPECT_EQ(ids(shelf.info(film("middle.mp4", 7'500'000), false)), (std::vector<std::string>{"540", "360"}));
    EXPECT_TRUE(ids(shelf.info(film("small.mp4", 600'000), false)).empty());
    EXPECT_EQ(ids(shelf.info(film("small.webm", 600'000), true)).size(), 3u);
    EXPECT_EQ(shelf.info(film("large.mp4", 30'000'000), false).at("seconds"), 60);
    EXPECT_EQ(text(shelf.info(film("notes.txt", 10), false), "error"), "unavailable");
    EXPECT_EQ(text(shelf.info((home.root() / "gone.mp4").string(), false), "error"), "missing");
    EXPECT_EQ(text(shelf.level(film("large.mp4", 30'000'000), "1080"), "error"), "bad_request");
}

// 触发场景:要 540 这一档,一直问到好;之后再要一次;原文件改过以后又要一次;还有一个压不出来的。
// 期望行为:进度往上走,好了给出文件;第二次直接给,不重压;文件变了重新压;压不出来回一次错误,不留半截文件。
TEST_F(MobileVideo, MakesEachVersionOnce) {
    VideoShelf shelf({{"fake", probe_fake, shrink_fake}});
    const auto path = film("large.mp4", 30'000'000);
    EXPECT_EQ(text(shelf.level(path, "540"), "state"), "working");
    const auto made = wait(shelf, path, "540");
    ASSERT_EQ(text(made, "state"), "ready") << made.dump();
    EXPECT_EQ(read(text(made, "path")), "960x540 650000");
    EXPECT_EQ(shelf.level(path, "540"), made);
    EXPECT_EQ(shrunk, 1);
    film("large.mp4", 31'000'000);
    EXPECT_NE(text(wait(shelf, path, "540"), "path"), text(made, "path"));
    EXPECT_EQ(shrunk, 2);
    EXPECT_EQ(text(wait(shelf, film("broken.mp4", 30'000'000), "360"), "error"), "unavailable");
    size_t left = 0;
    for (const auto& item : std::filesystem::directory_iterator(path_from_utf8(get_acecode_dir()) / "mobile" / "media"))
        left += item.path().extension() == ".part";
    EXPECT_EQ(left, 0u);
}

// 触发场景:正在压的时候后台要退出。
// 期望行为:马上停手,不等压完。
TEST_F(MobileVideo, StopsWithTheDaemon) {
    {
        VideoShelf shelf({{"fake", probe_fake, shrink_fake}});
        shelf.level(film("large.mp4", 30'000'000), "720");
        std::this_thread::sleep_for(50ms);
    }
    EXPECT_EQ(shrunk, 0);
    EXPECT_EQ(given_up, 1);
}

// 触发场景:用这台电脑真正的编码器压一段竖着拍的 2 秒视频(画面横着存,带旋转标记)。
// 期望行为:认得出是竖的;压出来还是竖的、时长不变、能再读出来。这台电脑什么编码器都没有就跳过。
TEST_F(MobileVideo, ShrinksWithTheEncoderOfThisComputer) {
    const auto sample = std::filesystem::path(ACECODE_TEST_FIXTURES) / "video" / "upright.mp4";
    bool any = false;
    for (const auto& maker : video_makers()) {
        const auto facts = maker.probe(path_to_utf8(sample));
        if (!facts) continue;
        any = true;
        std::cout << "[ encoder  ] " << maker.name << std::endl;
        EXPECT_EQ(facts->width, 720) << maker.name;
        EXPECT_EQ(facts->height, 960) << maker.name;
        EXPECT_NEAR(facts->seconds, 2, 0.2) << maker.name;
        const auto to = path_to_utf8(home.root() / (std::string(maker.name) + ".mp4"));
        VideoWork work;
        std::string error;
        ASSERT_TRUE(maker.shrink(path_to_utf8(sample), to, {360, 480, 300000, 64000}, work, error)) << maker.name << ": " << error;
        const auto after = maker.probe(to);
        ASSERT_TRUE(after) << maker.name;
        EXPECT_EQ(after->width, 360) << maker.name;
        EXPECT_EQ(after->height, 480) << maker.name;
        EXPECT_NEAR(after->seconds, 2, 0.3) << maker.name;
        EXPECT_EQ(read(to).substr(4, 4), "ftyp") << maker.name;
        // 没人要了就停,不算出错。
        VideoWork dropped;
        dropped.stop();
        EXPECT_FALSE(maker.shrink(path_to_utf8(sample), to + "2", {360, 480, 300000, 64000}, dropped, error));
        EXPECT_TRUE(error.empty()) << error;
    }
    if (!any) GTEST_SKIP() << "This computer has no encoder";
}

// 触发场景:ffmpeg 报告一段横着存、带旋转标记的视频,和一个只有声音的文件。
// 期望行为:尺寸按转正以后算;只有声音的不当视频。
TEST_F(MobileVideo, ReadsWhatFfmpegSays) {
    const auto facts = read_ffmpeg_facts(
        "  Duration: 00:01:02.50, start: 0.000000, bitrate: 932 kb/s\n"
        "  Stream #0:0[0x1](und): Video: h264 (High) (avc1 / 0x31637661), yuv420p(tv, bt709), 1920x1080 [SAR 1:1 DAR 16:9], 890 kb/s\n"
        "      Side data:\n        displaymatrix: rotation of -90.00 degrees\n  Stream #0:1: Audio: aac\n");
    ASSERT_TRUE(facts);
    EXPECT_DOUBLE_EQ(facts->seconds, 62.5);
    EXPECT_EQ(facts->width, 1080);
    EXPECT_EQ(facts->height, 1920);
    EXPECT_FALSE(read_ffmpeg_facts("  Duration: 00:01:02.50, start: 0\n  Stream #0:0: Audio: mp3, 44100 Hz\n"));
    EXPECT_FALSE(read_ffmpeg_facts("No such file or directory\n"));
}
} // namespace

// 触发场景:手机点开会话里一段视频,先问有哪些清晰度,再要一档;又拿一个没给过的编号来问。
// 期望行为:经同一条「问一句答一句」的通道回答;没给过的编号问不到,回答里没有电脑上的路径。
TEST_F(MobileLocalHost, VideoQuestionsNameFilesById) {
    const auto sample = std::filesystem::path(project) / "film.mp4";
    std::filesystem::copy_file(std::filesystem::path(ACECODE_TEST_FIXTURES) / "video" / "upright.mp4", sample);
    store(project, "s1");
    SessionBridge bridge(services(), everything());
    ask(bridge, {{"type", "list"}});
    const auto about = [&](Json more) {
        more.update({{"workspace", digest(project).substr(0, 32)}, {"session", "s1"}});
        return more;
    };
    ask(bridge, {{"type", "watch"}, {"watch", "w"}, {"workspace", digest(project).substr(0, 32)}, {"session", "s1"}});
    const auto file = text(inquire(bridge, about({{"topic", "locate"}, {"link", "film.mp4"}})).at("file"), "id");
    EXPECT_EQ(text(inquire(bridge, about({{"topic", "video"}, {"file", randomId()}})), "error"), "missing");
    const auto info = inquire(bridge, about({{"topic", "video"}, {"file", file}, {"foreign", true}}));
    if (text(info, "error") == "unavailable") GTEST_SKIP() << "This computer has no encoder";
    ASSERT_TRUE(info.contains("levels")) << info.dump();
    Json answer;
    for (int i = 0; i < 300; ++i) {
        answer = inquire(bridge, about({{"topic", "video"}, {"file", file}, {"level", "360"}}));
        if (text(answer, "state") != "working") break;
        std::this_thread::sleep_for(100ms);
    }
    ASSERT_EQ(text(answer, "state"), "ready") << answer.dump();
    EXPECT_EQ(text(answer.at("file"), "name"), "film_360p.mp4");
    EXPECT_EQ(answer.dump().find(".acecode"), std::string::npos);
    const auto piece = ask(bridge, {{"type", "fetch"}, {"watch", "w"}, {"file", text(answer.at("file"), "id")}, {"offset", 0}});
    EXPECT_EQ(contents(piece).substr(4, 4), "ftyp");
}
} // namespace acecode::daemon
#endif
