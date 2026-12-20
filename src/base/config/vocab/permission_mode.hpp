#pragma once

// 权限模式的词汇表(P2-05 自 permissions.hpp 拆出):config 只需要解析 / 序列化模式名,
// 不该依赖整个 PermissionManager。config/vocab 只能 include 标准库(R6)。

#include <optional>
#include <string>

namespace acecode {

// Permission mode for the current session
enum class PermissionMode {
    Default,      // Prompt for write/exec tools, auto-allow read-only
    // Auto keeps the file and command fast paths. With a usable sandbox,
    // eligible calls still awaiting approval go to the reviewer.
    Auto,
    Yolo,         // Auto-allow all tool permissions without prompting (no sandbox)
    Plan,         // Explore and write only the active plan file before approval
};

inline const char* permission_mode_name(PermissionMode m) {
    switch (m) {
        case PermissionMode::Default:    return "default";
        case PermissionMode::Auto:       return "auto";
        case PermissionMode::Yolo:       return "yolo";
        case PermissionMode::Plan:       return "plan";
    }
    return "unknown";
}

// 模式名解析的唯一入口:别名(auto-review / accept-edits / acceptEdits = auto)只在这里
// 维护。返回 nullopt = 未知名字,调用方自己决定报错还是回退。
inline std::optional<PermissionMode> parse_permission_mode_name(std::string name) {
    // 去两端空白。
    while (!name.empty() && (name.back() == ' ' || name.back() == '\t' ||
                             name.back() == '\r' || name.back() == '\n')) {
        name.pop_back();
    }
    std::size_t start = 0;
    while (start < name.size() && (name[start] == ' ' || name[start] == '\t')) ++start;
    name = name.substr(start);
    if (name == "default") return PermissionMode::Default;
    if (name == "auto" || name == "auto-review" || name == "accept-edits" || name == "acceptEdits") {
        return PermissionMode::Auto;
    }
    if (name == "yolo") return PermissionMode::Yolo;
    if (name == "plan") return PermissionMode::Plan;
    return std::nullopt;
}

// 解析后再序列化:把别名归一成线上名("accept-edits" → "auto"),未知名原样返回。
inline std::string canonical_permission_mode_name(const std::string& name) {
    if (auto mode = parse_permission_mode_name(name)) return permission_mode_name(*mode);
    return name;
}

} // namespace acecode
