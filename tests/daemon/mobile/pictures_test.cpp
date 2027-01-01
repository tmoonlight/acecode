#ifdef ACECODE_ENABLE_MOBILE_REMOTE
// 手机上看图:用户发的图、AI 看过的图都带着编号和宽高下发,手机按比例留好位置再去取。
#include "daemon/mobile/present.hpp"
#include "session/attachment_store.hpp"
#include "session/output_attachments.hpp"
#include "session/session_serializer.hpp"
#include "test_support/daemon/mobile_local_host.hpp"
#include "utils/base64.hpp"
#include <fstream>

namespace acecode::daemon {
namespace {
// 一张 3×2 的真 PNG。
std::string png() {
    return *base64_decode("iVBORw0KGgoAAAANSUhEUgAAAAMAAAACCAIAAAASFvFNAAAAEElEQVR4nGM4YWMDQQxwFgBOXAeBuVbRxAAAAABJRU5ErkJggg==");
}
ChatMessage said(const std::string& role, const std::string& content, const std::string& uuid) {
    ChatMessage message;
    message.role = role; message.content = content; message.uuid = uuid; message.timestamp = "2026-12-30T01:02:03Z";
    return message;
}
} // namespace

// 触发场景:用户发了一张图和一份文本,AI 又用工具看了一张图;其中一张图的文件头是坏的。
// 期望行为:两行都带 images,好图有宽高、坏图没有宽高但照样能取;路径不出电脑;按编号取回来的内容与磁盘相同;
// 附件名照旧列出,手机靠它显示非图片文件。
TEST_F(MobileLocalHost, PicturesArriveWithTheirShape) {
    const auto directory = SessionStorage::get_project_dir(project);
    const std::string broken = "not a picture at all";
    const auto photo = save_attachment(directory, "chat", "photo.png", "image/png", png());
    const auto notes = save_attachment(directory, "chat", "notes.txt", "text/plain", "hello");
    const auto seen = save_attachment(directory, "chat", "seen.png", "image/png", broken);
    ASSERT_TRUE(photo && notes && seen);
    auto asked = said("user", "看这张图", "0b7c0000-0000-4000-8000-000000000001");
    asked.metadata["attachments"] = {attachment_to_json(*photo), attachment_to_json(*notes)};
    auto looked = said("tool", "[image: seen.png]", "");
    looked.tool_call_id = "call-1";
    looked.metadata = {{"tool_name", "show_image"}, {"tool_success", true}};
    looked.content_parts = output_attachments_to_content_parts(Json::array({attachment_to_json(*seen)}));
    store(project, "chat");
    {
        std::ofstream out(SessionStorage::session_path(directory, "chat"), std::ios::binary);
        for (const auto& message : {asked, looked}) out << serialize_message(message) << "\n";
    }
    SessionBridge bridge(services(), everything());
    ask(bridge, {{"type", "list"}});
    const auto shown = ask(bridge, {{"type", "watch"}, {"watch", "w"}, {"workspace", digest(project).substr(0, 32)}, {"session", "chat"}});
    const auto& rows = shown.at("items");
    ASSERT_EQ(rows.size(), 2u) << shown.dump();
    EXPECT_EQ(rows.at(0).at("attachments"), Json::array({"photo.png", "notes.txt"}));
    ASSERT_EQ(rows.at(0).at("images").size(), 1u);
    const auto& first = rows.at(0).at("images").at(0);
    EXPECT_EQ(first.value("width", 0), 3);
    EXPECT_EQ(first.value("height", 0), 2);
    EXPECT_EQ(text(rows.at(1), "activity"), "image");
    const auto& second = rows.at(1).at("images").at(0);
    EXPECT_FALSE(second.contains("width"));
    EXPECT_EQ(shown.dump().find(directory), std::string::npos);
    EXPECT_EQ(text(second, "path"), "seen.png");
    for (const auto& [image, bytes] : {std::pair{first, png()}, std::pair{second, broken}}) {
        const auto piece = ask(bridge, {{"type", "fetch"}, {"watch", "w"}, {"file", text(image, "id")}, {"offset", 0}});
        EXPECT_EQ(base64_decode(text(piece, "data")).value_or(""), bytes);
    }
}

// 触发场景:一轮结束,手机在回复下面写「几点、用了多少」。
// 期望行为:收尾那一行带上结束的时刻;旧记录没有时刻就不带,手机也就不显示。
TEST(MobilePresentation, AFinishedTurnSaysWhenItEnded) {
    EXPECT_EQ(presentation::turn_ended("u", 2500, 1767000000000, "completed", {}).at("at"), 1767000000000);
    EXPECT_FALSE(presentation::turn_ended("u", 2500, 0, "completed", {}).contains("at"));
}
} // namespace acecode::daemon
#endif
