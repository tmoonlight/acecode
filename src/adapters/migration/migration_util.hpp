#pragma once

// 迁移模块内部共用的小工具:读文件、去掉 Windows 扩展路径前缀、路径比较键、时间换算。

#include <nlohmann/json.hpp>

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>

namespace acecode::migration {

std::optional<std::string> read_text_file(const std::filesystem::path& path,
                                          std::size_t max_bytes = 64u * 1024u * 1024u);

// 读 JSON;允许 // 与 /* */ 注释和结尾逗号(OpenCode 的 opencode.jsonc 写法)。
std::optional<nlohmann::json> read_json_file(const std::filesystem::path& path);

// Codex 记录的 cwd 常带 "\\?\" 前缀,显示与比较前去掉。
std::string strip_extended_prefix(std::string path);

// 比较用的路径键:规范化、统一斜杠,Windows 上不区分大小写。
std::string path_compare_key(const std::string& path);

bool directory_exists(const std::string& path);
bool file_exists(const std::filesystem::path& path);

std::string iso8601_from_ms(std::int64_t ms);
std::int64_t ms_from_iso8601(const std::string& text);
std::int64_t file_mtime_ms(const std::filesystem::path& path);

// 显示用:把主目录换成 ~。
std::string display_path(const std::string& path, const std::string& home);

std::string truncate_title(const std::string& text, std::size_t max_bytes = 80);

std::string sha256_of_text(const std::string& text);

} // namespace acecode::migration
