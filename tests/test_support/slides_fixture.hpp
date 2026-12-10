#pragma once

// 幻灯片测试共用:样例文件、照工具的做法执行一串指令再重新打开。
// 设了环境变量 ACE_SLIDES_OUT(目录)时,每个用例把存出的文件留在那里,拿去用真 PowerPoint 打开。
#include "slides/deck_edit.hpp"
#include "slides/deck_model.hpp"
#include "slides/pptx_check.hpp"

#include <gtest/gtest.h>
#include <nlohmann/json.hpp>

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <string>

namespace acecode_test::slides {

using namespace acecode::slides;
using nlohmann::json;

inline std::string read_bytes(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

inline std::string fixture() {
    return read_bytes(std::filesystem::path(__FILE__).parent_path().parent_path() / "fixtures/slides/features.pptx");
}

// 2 x 1 像素的 PNG。
inline std::string tiny_png() {
    const unsigned char bytes[] = {0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A, 0, 0, 0, 13, 'I', 'H', 'D', 'R', 0, 0, 0, 2, 0, 0, 0, 1,
        8, 2, 0, 0, 0, 0x7B, 0x40, 0xE8, 0xDD, 0, 0, 0, 0x0F, 'I', 'D', 'A', 'T', 0x78, 0x9C, 0x63, 0xF8, 0xCF, 0xC0, 0x00, 0x44, 0xFF,
        0x01, 0x08, 0x00, 0x01, 0xFF, 0xB2, 0xDA, 0x0B, 0x5C, 0, 0, 0, 0, 'I', 'E', 'N', 'D', 0xAE, 0x42, 0x60, 0x82};
    return std::string(reinterpret_cast<const char*>(bytes), sizeof(bytes));
}

struct Edited {
    DeckEditResult result;
    std::unique_ptr<PptxPackage> package; // 存盘前的修补做完、重新打开的样子
};

// 照工具的做法:执行指令 → 存 → 修补检查 → 重新打开。
inline Edited edit(const std::string& source, const json& edits, const PptxPackage* copied_from = nullptr) {
    Edited out;
    auto package = PptxPackage::open(source);
    EXPECT_TRUE(package);
    DeckEditOptions options;
    options.copied_from = copied_from;
    options.read_image = [](const std::string& path, std::string& error) -> std::optional<std::string> {
        if (path == "logo.png") return tiny_png();
        error = "picture not found: " + path;
        return std::nullopt;
    };
    out.result = apply_deck_edits(*package, edits, options);
    if (!out.result.ok) return out;
    const auto saved = package->save();
    EXPECT_TRUE(saved);
    const auto prepared = prepare_for_save(*saved, source);
    EXPECT_TRUE(prepared.problems.empty()) << prepared.problems.front();
    EXPECT_FALSE(prepared.bytes.empty()) << prepared.error;
    if (const char* folder = std::getenv("ACE_SLIDES_OUT")) {
        const auto* test = testing::UnitTest::GetInstance()->current_test_info();
        std::ofstream(std::filesystem::path(folder) / (std::string(test->name()) + ".pptx"), std::ios::binary) << prepared.bytes;
    }
    out.package = PptxPackage::open(prepared.bytes);
    EXPECT_TRUE(out.package);
    return out;
}

inline Edited edit(const json& edits) { return edit(fixture(), edits); }

inline SlideModel slide(const PptxPackage& package, std::size_t number) {
    auto model = load_slide(package, package.slides().at(number - 1));
    EXPECT_TRUE(model);
    return std::move(*model);
}

inline int count(const std::string& text, const std::string& wanted) {
    int total = 0;
    for (auto at = text.find(wanted); at != std::string::npos; at = text.find(wanted, at + wanted.size())) ++total;
    return total;
}

} // namespace acecode_test::slides
