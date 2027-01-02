#pragma once

// /api/files 的纯函数业务逻辑 — Web UI SidePanel 的"文件 / 预览" tab 后端。
//
// 四个核心函数都不依赖 Crow,handlers/server.cpp 只做 HTTP 解析 + 序列化:
//   - validate_path_within: cwd + 用户给的相对/绝对 path → 解析后必须落在 cwd 子树
//   - resolve_preview_path:把文件详情请求解析为任意本地绝对路径
//   - list_directory: 返回指定目录的直接子项(不递归),按 dir 优先 + name 字典序排序
//   - read_file_content: 读文件原文,5MB cap + 二进制嗅探(前 512 字节出现 \0)
//
// 安全:
//   - 文件树 / Git 的 cwd 必须 ∈ allowed_cwds(由 caller 从 daemon deps 构造,
//     通常 = {deps.cwd}),并用 prefix 比较限制在 workspace 内。
//   - 已鉴权的文件详情端点明确允许任意本地文件;它只用
//     resolve_preview_path 规范化目标,不获得目录枚举 / Git 能力。
//
// 噪音目录硬编码黑名单(NOISE_DIRS),始终过滤,与 show_hidden 无关。
// 隐藏文件(以 . 开头)默认过滤,show_hidden=true 时透出 — 但 NOISE_DIRS 黑名单
// 优先级更高(.git 永远不出)。
// 符号链接 / Windows reparse point 目录默认不展示,避免点击后解析到 workspace 外
// 而在前端表现为 400 错误。
//
// 5MB 上限 / 二进制嗅探的具体阈值在 .cpp 里以 constexpr 定义。

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <variant>
#include <vector>

namespace acecode::web {

struct FileEntry {
    std::string name;        // 仅 basename,不含路径
    std::string path;        // 相对 cwd 的 forward-slash 路径(供前端拼回 URL)
    std::string kind;        // "file" | "dir"
    std::optional<std::uint64_t> size;        // 仅 kind="file" 才填
    std::optional<std::int64_t>  modified_ms; // unix epoch ms
};

enum class FileErrorKind {
    UnknownWorkspace,    // cwd 不在 allowed_cwds → HTTP 400
    PathOutsideWorkspace,// 越权 → HTTP 400
    NotFound,            // path 不存在或非目标 kind → HTTP 404
    TooLarge,            // 文件超 5 MB → HTTP 415
    Binary,              // 二进制(前 512 字节出现 \0) → HTTP 415
    IoError,             // 读盘失败 → HTTP 500
};

struct FileError {
    FileErrorKind kind;
    std::uint64_t size = 0; // 仅 TooLarge 时填,供前端展示给用户看
    std::string message;     // 给日志,不一定上抛给前端
};

// cwd:用户提供的 workspace 绝对路径(URL query 原样传入)。
// path:用户提供的相对路径(可空 = cwd 根本身)。
// allowed_cwds:caller 维护的白名单(daemon 进程的 cwd / 已注册 workspace cwd)。
//
// 成功:返回解析后的绝对 fs::path(canonical_file_path 的结果,正被整份替换的文件也不会得到临时名)。
// 失败:返回 FileError(UnknownWorkspace / PathOutsideWorkspace)。
//
// 不验证 path 是否真实存在 — 由 caller(list_directory / read_file_content)处理。
std::variant<std::filesystem::path, FileError>
validate_path_within(const std::string& cwd,
                     const std::string& path,
                     const std::vector<std::string>& allowed_cwds);

// 文件详情端点专用:cwd 必须是绝对路径;path 为绝对路径时直接使用,否则
// 拼到 cwd 下。返回 canonical_file_path 后的目标,不要求目标位于 cwd / workspace。
// 目录树 / Git 路由不得调用此函数——它们必须继续使用 validate_path_within。
std::variant<std::filesystem::path, FileError>
resolve_preview_path(const std::string& cwd,
                     const std::string& path);

// 文件编辑端点专用:按 resolve_preview_path 解析目标,再要求目标落在某个
// allowed_cwds 根之内。只看文件最终在哪,不要求 cwd 本身在白名单里 ——
// 详情页签打开绝对路径时 cwd 可能是文件所在的子目录,或同一目录的另一种
// 写法(Windows 上用户目录常是 junction,C:\Users\x 与 N:\Users\x 指向同处)。
// 比较两侧都先解析成磁盘上的位置;不在任何根内返回 UnknownWorkspace。
std::variant<std::filesystem::path, FileError>
resolve_editable_path(const std::string& cwd,
                      const std::string& path,
                      const std::vector<std::string>& allowed_cwds);

// 列出 abs_dir 下的直接子项(不递归)。abs_dir 必须先经 validate_path_within。
//
// 行为:
//   - abs_dir 不存在或非目录 → FileError{NotFound}
//   - 默认过滤名称以 `.` 开头的项(show_hidden=true 时透出)
//   - 始终过滤名称在 NOISE_DIRS 内的项(.git / node_modules / dist / build /
//     __pycache__ / .venv / venv / target / .next / .cache),不受 show_hidden 影响
//   - 始终过滤符号链接 / Windows reparse point 目录,不递归跟随软连接
//   - 排序:kind=dir 优先,然后按 name 字典序(case-sensitive)
//   - FileEntry::path 用 cwd 的相对路径(forward-slash 归一,跨平台)
//   - 收够 limit 项就停,不再查后面的;得到恰好 limit 项说明可能没列全
std::variant<std::vector<FileEntry>, FileError>
list_directory(const std::filesystem::path& abs_dir,
               const std::filesystem::path& abs_cwd,
               bool show_hidden,
               bool show_noise = false,
               std::size_t limit = static_cast<std::size_t>(-1));

// 读 abs_file 原文。调用方先解析预览目标。check_only 在嗅探通过后返回空串。
//
// 行为:
//   - abs_file 不存在或为目录 → FileError{NotFound}
//   - file_size > 5 MB → FileError{TooLarge, size=N}
//   - 前 512 字节(或文件尾,取小)中出现 \0 → FileError{Binary}
//   - 否则一次性 read 完整文件,返回 std::string(原始字节,不强转编码)
std::variant<std::string, FileError>
read_file_content(const std::filesystem::path& abs_file, bool check_only = false);

} // namespace acecode::web
