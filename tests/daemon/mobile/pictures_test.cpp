#ifdef ACECODE_ENABLE_MOBILE_REMOTE
// 手机上看图:用户发的图、AI 看过的图都带着编号和宽高下发,手机按比例留好位置再去取。
#include "daemon/mobile/media_shelf.hpp"
#include "daemon/mobile/present.hpp"
#include "image/image_processor.hpp"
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
        EXPECT_EQ(contents(piece), bytes);
    }
}

// 一张 2400×1800 的位图,13 MB,有渐变也有细节。
std::string large_picture() {
    const int width = 2400, height = 1800;
    const auto number = [](uint32_t value) { return std::string{char(value), char(value >> 8), char(value >> 16), char(value >> 24)}; };
    std::string out = "BM" + number(54 + width * height * 3) + number(0) + number(54) + number(40) + number(width) + number(height) +
        std::string("\1\0\x18\0", 4) + number(0) + number(width * height * 3) + number(2835) + number(2835) + number(0) + number(0);
    for (int y = 0; y < height; ++y)
        for (int x = 0; x < width; ++x) out += {char(x * 255 / width), char(y * 255 / height), char((x / 40 + y / 40) % 2 * 90)};
    return out;
}

// 触发场景:手机打开一张 13 MB 的图,先要压缩版,再看原图;断开重连后接着取那份压缩版;还有一张本来就小的图。
// 期望行为:压缩版不到 300 KB、长边 1600、比例不变,原图照样取得到;重连后不用重新问,旧编号还认得;小图直接说
// 用原图,不另做一份;没给过的编号问不到。
TEST_F(MobileLocalHost, PicturesAreOfferedSmallerFirst) {
    const auto folder = std::filesystem::path(project);
    std::ofstream(folder / "large.bmp", std::ios::binary) << large_picture();
    std::ofstream(folder / "small.png", std::ios::binary) << png();
    store(project, "s1");
    const Json where = {{"workspace", digest(project).substr(0, 32)}, {"session", "s1"}};
    const auto opened = [&](SessionBridge& bridge) {
        ask(bridge, {{"type", "list"}});
        Json watch = {{"type", "watch"}, {"watch", "w"}};
        watch.update(where);
        ask(bridge, watch);
    };
    const auto question = [&](SessionBridge& bridge, Json more) {
        more.update(where);
        return inquire(bridge, more);
    };
    SessionBridge bridge(services(), everything());
    opened(bridge);
    const auto large = question(bridge, {{"topic", "locate"}, {"link", "large.bmp"}}).at("file");
    const auto answer = question(bridge, {{"topic", "picture"}, {"file", large.at("id")}});
    ASSERT_TRUE(answer.contains("file")) << answer.dump();
    const auto& small = answer.at("file");
    EXPECT_EQ(text(small, "name"), "large.jpg");
    EXPECT_LE(small.at("size"), 300 * 1024);
    EXPECT_EQ(answer.dump().find(".acecode"), std::string::npos);
    EXPECT_EQ(question(bridge, {{"topic", "picture"}, {"file", large.at("id")}}).at("file"), small);

    SessionBridge again(services(), everything());
    opened(again);
    std::string received;
    while (received.size() < small.at("size")) {
        const auto piece = contents(ask(again, {{"type", "fetch"}, {"watch", "w"}, {"file", small.at("id")}, {"offset", received.size()}}));
        ASSERT_FALSE(piece.empty());
        received += piece;
    }
    const auto info = image::probe_image_info(received);
    ASSERT_TRUE(info);
    EXPECT_EQ(info->width, 1600);
    EXPECT_EQ(info->height, 1200);
    const auto plain = question(again, {{"topic", "locate"}, {"link", "small.png"}}).at("file");
    EXPECT_TRUE(flag(question(again, {{"topic", "picture"}, {"file", plain.at("id")}}), "original"));
    EXPECT_EQ(text(question(again, {{"topic", "picture"}, {"file", randomId()}}), "error"), "missing");
}

// 触发场景:横着存、靠 EXIF 标记转正的照片压小以后。
// 期望行为:标记跟着写进新图,手机上还是正的;没有标记、不是 JPEG 的按不用转处理,残缺的头也不会读越界。
TEST(MobilePicture, KeepsPhotosUpright) {
    const std::string plain("\xFF\xD8\xFF\xDA\0\x02", 6);
    EXPECT_EQ(photo_orientation(plain), 1);
    for (const int turn : {3, 6, 8}) EXPECT_EQ(photo_orientation(turned(plain, turn)), turn);
    EXPECT_EQ(turned(plain, 1), plain);
    // 相机写的是小端。
    const std::string camera("\xFF\xD8\xFF\xE1\0\x22" "Exif\0\0II\x2A\0\x08\0\0\0\x01\0\x12\x01\x03\0\x01\0\0\0\x06\0\0\0\0\0\0\0", 38);
    EXPECT_EQ(photo_orientation(camera), 6);
    for (size_t cut = 0; cut < camera.size(); ++cut) photo_orientation(camera.substr(0, cut));
    EXPECT_EQ(photo_orientation("GIF89a"), 1);
}

// 触发场景:一轮结束,手机在回复下面写「几点、用了多少」。
// 期望行为:收尾那一行带上结束的时刻;旧记录没有时刻就不带,手机也就不显示。
TEST(MobilePresentation, AFinishedTurnSaysWhenItEnded) {
    EXPECT_EQ(presentation::turn_ended("u", 2500, 1767000000000, "completed", {}).at("at"), 1767000000000);
    EXPECT_FALSE(presentation::turn_ended("u", 2500, 0, "completed", {}).contains("at"));
}
} // namespace acecode::daemon
#endif
