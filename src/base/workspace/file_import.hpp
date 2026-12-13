#pragma once

// 把系统里的文件 / 文件夹复制进工作区的某个目录 —— 右侧文件树「从系统拖进来」的后端。
// 照 VS Code 桌面版资源管理器的外部拖入(ExternalFileImport):桌面壳交出被拖文件的
// 本机路径,这里在本机直接复制,不经过网页搬内容,大文件和文件夹都一样。
//
// 只做文件系统操作,不依赖 Crow。调用方先用 validate_path_within 把目标目录限制在
// 已登记的工作区里,再把拖进来的绝对路径交给 import_into_directory。
//
// 规则(docs/web-chat/file-tree-external-drop.md):
//   - 重名:Ask 时只报冲突清单、一个字节都不写;Replace 覆盖同名文件,同名文件夹
//     合并(里面同名的文件覆盖,其它保留,不删除任何已有内容);KeepBoth 改名为
//     「名字 (2).扩展名」。一个是文件一个是文件夹时不覆盖,记为失败。
//   - 同一批里两个源同名:后一个自动编号,不会互相覆盖。
//   - 源就是目标位置上的那一项(从资源管理器把工作区里的文件拖回原目录):Replace
//     算跳过,KeepBoth 照常复制一份带编号的。
//   - 文件夹拖进它自己或它的子目录:拒绝(否则会无限递归)。
//   - 文件夹里的符号链接 / 联接点不跟进去:能建同样的链接就建,建不了就跳过并计数。

#include <cstddef>
#include <filesystem>
#include <string>
#include <vector>

namespace acecode::web {

enum class FileImportConflict { Ask, Replace, KeepBoth };

struct FileImportClash {
    std::string name;
    bool directory = false;
};

struct FileImportItem {
    std::string source_name;  // 源的名字
    std::string name;         // 实际落到目标目录里的名字(编号后可能不同)
    bool directory = false;
    std::string status;       // imported / skipped / failed
    // skipped: same_location;failed: invalid / missing / into_itself / type_mismatch / io
    std::string reason;
    std::string detail;       // 系统错误文本(已转 UTF-8)
    std::size_t entries_failed = 0;  // 文件夹里没复制成的条目数
    std::size_t links_skipped = 0;   // 文件夹里跳过的符号链接 / 联接点
};

struct FileImportResult {
    // Ask 且目标目录里已有同名项时非空:此时什么都没写,items 为空。
    std::vector<FileImportClash> clashes;
    std::vector<FileImportItem> items;
    // 被覆盖的已有文件,调用方据此失效智能体的读取记录。
    std::vector<std::filesystem::path> overwritten_files;
};

// target_dir 必须是已存在的目录;sources 是本机绝对路径。
FileImportResult import_into_directory(const std::filesystem::path& target_dir,
                                       const std::vector<std::filesystem::path>& sources,
                                       FileImportConflict conflict);

// 「保留两者」的编号名:文件 a.txt → a (2).txt,a.tar.gz → a.tar (2).gz,.env → .env (2);
// 文件夹 docs → docs (2)。n 从 2 开始。
std::string numbered_copy_name(const std::string& name, bool directory, int n);

} // namespace acecode::web
