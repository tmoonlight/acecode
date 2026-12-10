// 放映用的切换和动画。样例 playback.pptx 由 PowerPoint 生成,playback.json 是 PowerPoint 自己报出来的时间轴
// (对象、段落、进入还是退出、怎么触发、延时、时长),这里逐条对照。
#include "slides/deck_playback.hpp"
#include "test_support/slides_fixture.hpp"

#include <cmath>

namespace {

using namespace acecode_test::slides;

std::filesystem::path fixtures() {
    return std::filesystem::path(__FILE__).parent_path().parent_path() / "fixtures/slides";
}

double length_of(const json& item) {
    double length = item.value("duration", 0.0);
    if (item.value("reverse", false)) length *= 2;
    if (item.contains("repeat") && item["repeat"].is_number()) length *= item["repeat"].get<double>();
    return length;
}

double length_of_effect(const json& effect) {
    double end = effect.value("duration", 0.0);
    for (const auto& behavior : effect["behaviors"]) end = std::max(end, behavior.value("start", 0.0) + length_of(behavior));
    return end;
}

constexpr int kOnClick = 1;
constexpr int kWithPrevious = 2;

} // namespace

// 场景:读 PowerPoint 做的七页样例。期望:每条动画的对象、段落、进入退出、从单击算起的开始时间、时长都与
// PowerPoint 报的一致;一次单击归为一步;不用单击的那步标成自动;点别的对象才触发的不算在内。
TEST(SlidesPlayback, MatchesTheTimelinePowerPointReports) {
    const auto package = PptxPackage::open(read_bytes(fixtures() / "playback.pptx"));
    ASSERT_TRUE(package);
    const auto expected = json::parse(read_bytes(fixtures() / "playback.json"));
    const auto playback = deck_playback(*package);
    ASSERT_EQ(playback.size(), expected.size());
    for (std::size_t i = 0; i < expected.size(); ++i) {
        const auto& slide = playback[i];
        const auto where = "slide " + std::to_string(i + 1);
        EXPECT_EQ(slide["hidden"], expected[i]["hidden"]) << where;
        if (expected[i]["entry"] == 0) {
            EXPECT_TRUE(slide["transition"].is_null()) << where;
        } else {
            EXPECT_EQ(slide["transition"]["duration"].get<double>(), expected[i]["duration"].get<double>()) << where;
            EXPECT_EQ(slide["transition"]["click"], expected[i]["click"]) << where;
            EXPECT_EQ(!slide["transition"]["after"].is_null(), expected[i]["time"].get<bool>()) << where;
            if (expected[i]["time"]) {
                EXPECT_EQ(slide["transition"]["after"].get<double>(), expected[i]["after"].get<double>()) << where;
            }
        }
        int step = -1;
        std::size_t at = 0;
        double group_start = 0;
        double group_end = 0;
        for (const auto& wanted : expected[i]["effects"]) {
            const auto name = where + " " + wanted["name"].get<std::string>();
            const int trigger = wanted["trigger"];
            if (trigger == kOnClick || step < 0) {
                ++step;
                at = 0;
                group_start = group_end = 0;
            } else if (trigger != kWithPrevious) {
                group_start = group_end; // 上一项之后
            }
            ASSERT_LT(static_cast<std::size_t>(step), slide["steps"].size()) << name;
            const auto& effects = slide["steps"][static_cast<std::size_t>(step)]["effects"];
            ASSERT_LT(at, effects.size()) << name;
            const auto& effect = effects[at++];
            if (at == 1) {
                EXPECT_EQ(slide["steps"][static_cast<std::size_t>(step)]["auto"].get<bool>(), trigger != kOnClick) << name;
            }
            EXPECT_EQ(effect["shape"], wanted["shape"]) << name;
            if (wanted["paragraph"].is_number()) {
                EXPECT_EQ(effect["paragraphs"][0].get<int>() + 1, wanted["paragraph"].get<int>()) << name;
            } else {
                EXPECT_FALSE(effect.contains("paragraphs")) << name;
            }
            EXPECT_EQ(effect["kind"] == "exit", wanted["exit"].get<bool>()) << name;
            EXPECT_EQ(effect["start"].get<double>(), group_start + wanted["delay"].get<double>()) << name;
            const double duration = wanted["duration"];
            EXPECT_NEAR(length_of_effect(effect), duration, duration * 0.1) << name;
            group_end = std::max(group_end, effect["start"].get<double>() + duration);
        }
        EXPECT_EQ(slide["steps"].size(), static_cast<std::size_t>(step + 1)) << where;
    }
}

// 场景:几种有代表性的效果。期望:文件里写的变化原样交出来,单位换成好用的。
TEST(SlidesPlayback, HandsOverWhatChanges) {
    const auto package = PptxPackage::open(read_bytes(fixtures() / "playback.pptx"));
    const auto playback = deck_playback(*package);
    const auto& fly = playback[0]["steps"][0]["effects"][0];
    EXPECT_EQ(fly["behaviors"][0]["attribute"], "style.visibility");
    EXPECT_EQ(fly["behaviors"][2]["attribute"], "ppt_y");
    EXPECT_EQ(fly["behaviors"][2]["points"][0]["value"], "1+#ppt_h/2");
    const auto& wipe = playback[0]["steps"][0]["effects"][2]["behaviors"][1];
    EXPECT_EQ(wipe["type"], "filter");
    EXPECT_EQ(wipe["filter"].get<std::string>().substr(0, 5), "wipe(");
    const auto& emphasis = playback[2]["steps"][0]["effects"];
    EXPECT_EQ(emphasis[0]["behaviors"][0]["type"], "rotate");
    EXPECT_EQ(emphasis[0]["behaviors"][0]["by"].get<double>(), 360);
    EXPECT_EQ(emphasis[1]["behaviors"][0]["type"], "scale");
    EXPECT_EQ(emphasis[1]["behaviors"][0]["by"][0].get<double>(), 1.5);
    EXPECT_EQ(playback[2]["steps"][1]["effects"][0]["behaviors"][0]["type"], "motion");
    EXPECT_EQ(playback[4]["transition"]["kind"], "cover");
    EXPECT_EQ(playback[4]["transition"]["attributes"]["dir"], "d");
    EXPECT_EQ(playback[6]["transition"]["attributes"]["spokes"], "8");
}

// 场景:没有动画的老样例、没有切换的页。期望:空的步骤,不出错。
TEST(SlidesPlayback, SlidesWithoutAnimationHaveNoSteps) {
    const auto playback = deck_playback(*PptxPackage::open(fixture()));
    ASSERT_EQ(playback.size(), 6u);
    EXPECT_GT(playback[0]["steps"].size(), 1u);
    EXPECT_EQ(playback[0]["transition"]["attributes"]["thruBlk"], "1");
    EXPECT_TRUE(playback[4]["steps"].empty());
}
