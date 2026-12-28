#include <gtest/gtest.h>

#include "desktop/page_annotation_session.hpp"
#include "desktop/page_annotation_shared.hpp"

using namespace acecode::desktop;

// 触发场景:桌面壳把主界面的批注样式和气泡代码嵌进来,拼进网页要执行的脚本。
// 期望行为:样式是合法的 JS 字符串,模块去掉了 export,需要的名字都在。
// 回归表现:网页里语法错误,批注点不开;或者气泡、按钮没有样式。
TEST(PageAnnotationSharedTest, EmbedsTheSameFilesAsTheInterface) {
    const auto styles = nlohmann::json::parse(page_annotation_shared_styles()).get<std::string>();
    for (const char* rule : {".ace-selection-annotation-bubble {", ".ace-annotation-area {", ".ace-selection-annotation-editor {",
                             ".ace-slide-float {", ".ace-slide-btn {"}) {
        EXPECT_NE(styles.find(rule), std::string::npos) << rule;
    }
    EXPECT_EQ(styles.find('\r'), std::string::npos);
    // 网页里没有主界面的样式打包,引入别的文件不会生效。
    EXPECT_EQ(styles.find("@import \""), std::string::npos);

    const auto& bubble = page_annotation_bubble_module();
    EXPECT_EQ(bubble.find("\nexport "), std::string::npos);
    EXPECT_EQ(bubble.find("\nimport "), std::string::npos);
    for (const char* name : {"const ANNOTATION_BUBBLE_PATH", "const ANNOTATION_BUBBLE_SIZE", "function placeAnnotationMarks("}) {
        EXPECT_NE(bubble.find(name), std::string::npos) << name;
    }
}

// 触发场景:轮询读状态(每 0.1 到 0.2 秒一次)和开始批注。
// 期望行为:只有带着界面配置的命令才附上界面源码。
TEST(PageAnnotationSharedTest, OnlyCommandsWithConfigurationCarryTheInterface) {
    const auto read = page_annotation_runtime_expression({{"action", "read"}, {"document_id", "a"}});
    const auto start = page_annotation_runtime_expression({{"action", "start"}, {"document_id", "a"}, {"chrome", nlohmann::json::object()}});
    EXPECT_EQ(read.find("placeAnnotationMarks"), std::string::npos);
    EXPECT_NE(start.find("placeAnnotationMarks"), std::string::npos);
    EXPECT_GT(start.size(), read.size() + 40000);
}
