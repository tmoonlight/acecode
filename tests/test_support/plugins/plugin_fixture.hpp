#pragma once

// 插件测试的公共夹具:独立的临时目录(数据目录 + 插件源目录),析构时整个删除,
// 不碰开发者真实的 ~/.acecode 与 ~/.claude。

#include "utils/utf8_path.hpp"

#include <filesystem>
#include <fstream>
#include <random>
#include <string>

namespace acecode_test {

class PluginTempDir {
public:
    explicit PluginTempDir(const std::string& tag) {
        root_ = std::filesystem::temp_directory_path() /
                ("acecode-plugins-" + tag + "-" + std::to_string(std::random_device{}()));
        std::error_code ec;
        std::filesystem::remove_all(root_, ec);
        std::filesystem::create_directories(root_);
    }
    ~PluginTempDir() {
        std::error_code ec;
        std::filesystem::remove_all(root_, ec);
    }
    PluginTempDir(const PluginTempDir&) = delete;
    PluginTempDir& operator=(const PluginTempDir&) = delete;

    const std::filesystem::path& root() const { return root_; }
    std::string data_dir() const { return acecode::path_to_utf8(root_ / "data"); }

    // 写一个文件(自动建父目录),内容按 UTF-8 原样写入。
    std::filesystem::path write(const std::string& relative, const std::string& content) const {
        const auto path = root_ / acecode::path_from_utf8(relative);
        std::filesystem::create_directories(path.parent_path());
        std::ofstream out(path, std::ios::binary);
        out << content;
        return path;
    }

private:
    std::filesystem::path root_;
};

} // namespace acecode_test
