#include "file_import.hpp"

#include "utils/encoding.hpp"
#include "utils/utf8_path.hpp"

#include <algorithm>
#include <cwctype>
#include <system_error>

namespace acecode::web {

namespace fs = std::filesystem;

namespace {

// 只用于文件 IO;Windows 上越过 MAX_PATH(复制深层的 node_modules 一类目录时常见)。
fs::path io_path(const fs::path& path) {
    return to_extended_length_path(path);
}

std::string error_text(const std::error_code& ec) {
    return ec ? ensure_utf8(ec.message()) : std::string{};
}

bool exists_no_follow(const fs::path& path) {
    std::error_code ec;
    const auto status = fs::symlink_status(io_path(path), ec);
    return !ec && fs::exists(status);
}

bool is_directory_follow(const fs::path& path) {
    std::error_code ec;
    return fs::is_directory(fs::status(io_path(path), ec)) && !ec;
}

bool same_component(const fs::path& a, const fs::path& b) {
#if defined(_WIN32)
    const std::wstring& left = a.native();
    const std::wstring& right = b.native();
    return left.size() == right.size() &&
           std::equal(left.begin(), left.end(), right.begin(), [](wchar_t x, wchar_t y) {
               return std::towlower(x) == std::towlower(y);
           });
#elif defined(__APPLE__)
    const std::string& left = a.native();
    const std::string& right = b.native();
    return left.size() == right.size() &&
           std::equal(left.begin(), left.end(), right.begin(), [](char x, char y) {
               const auto lx = (x >= 'A' && x <= 'Z') ? static_cast<char>(x - 'A' + 'a') : x;
               const auto ly = (y >= 'A' && y <= 'Z') ? static_cast<char>(y - 'A' + 'a') : y;
               return lx == ly;
           });
#else
    return a == b;
#endif
}

fs::path canonical_or_normal(const fs::path& path) {
    std::error_code ec;
    auto canonical = fs::weakly_canonical(io_path(path), ec);
    if (ec) return io_path(path).lexically_normal();
    return canonical;
}

// child 等于 parent,或在 parent 之内(两侧都先 canonical,大小写按平台规则比)。
bool same_or_inside(const fs::path& child, const fs::path& parent) {
    const auto c = canonical_or_normal(child);
    const auto p = canonical_or_normal(parent);
    auto ci = c.begin();
    for (auto pi = p.begin(); pi != p.end(); ++pi) {
        if (pi->empty()) continue;  // 末尾的分隔符
        if (ci == c.end() || !same_component(*ci, *pi)) return false;
        ++ci;
    }
    return true;
}

bool same_entry(const fs::path& a, const fs::path& b) {
    std::error_code ec;
    return fs::equivalent(io_path(a), io_path(b), ec) && !ec;
}

struct TreeCopy {
    bool overwrite = false;
    std::size_t entries_failed = 0;
    std::size_t links_skipped = 0;
    std::string first_error;
    std::vector<fs::path>* overwritten = nullptr;

    void fail(const std::error_code& ec) {
        ++entries_failed;
        if (first_error.empty()) first_error = error_text(ec);
    }

    void copy_file(const fs::path& from, const fs::path& to) {
        std::error_code ec;
        const bool existed = fs::exists(fs::symlink_status(to, ec));
        if (existed && !overwrite) {
            fail(std::make_error_code(std::errc::file_exists));
            return;
        }
        ec.clear();
        fs::copy_file(from, to,
                      overwrite ? fs::copy_options::overwrite_existing : fs::copy_options::none,
                      ec);
        if (ec) {
            fail(ec);
            return;
        }
        if (existed && overwritten) overwritten->push_back(to);
    }

    void copy_link(const fs::path& from, const fs::path& to) {
        std::error_code ec;
        if (fs::exists(fs::symlink_status(to, ec))) {
            ++links_skipped;
            return;
        }
        ec.clear();
        fs::copy_symlink(from, to, ec);
        if (ec) ++links_skipped;
    }

    // from / to 都已是 IO 形态。to 不存在时新建;已存在且是目录时合并进去。
    void copy_tree(const fs::path& from, const fs::path& to) {
        std::error_code ec;
        fs::create_directories(to, ec);
        if (ec || !fs::is_directory(to, ec)) {
            fail(ec ? ec : std::make_error_code(std::errc::not_a_directory));
            return;
        }
        ec.clear();
        fs::recursive_directory_iterator it(
            from, fs::directory_options::skip_permission_denied, ec);
        if (ec) {
            fail(ec);
            return;
        }
        const fs::recursive_directory_iterator end;
        while (it != end) {
            const fs::directory_entry entry = *it;
            const fs::path relative = entry.path().lexically_relative(from);
            const fs::path out = to / relative;
            std::error_code status_ec;
            const auto link_status = entry.symlink_status(status_ec);
            if (status_ec) {
                fail(status_ec);
            } else if (fs::is_symlink(link_status)) {
                copy_link(entry.path(), out);
            } else if (fs::is_directory(link_status)) {
                std::error_code dir_ec;
                fs::create_directories(out, dir_ec);
                if (dir_ec || !fs::is_directory(out, dir_ec)) {
                    fail(dir_ec ? dir_ec : std::make_error_code(std::errc::not_a_directory));
                    it.disable_recursion_pending();
                }
            } else if (fs::is_regular_file(link_status)) {
                copy_file(entry.path(), out);
            } else {
                // Windows 联接点等其它重解析点、设备文件:不跟进去,也不复制。
                ++links_skipped;
                it.disable_recursion_pending();
            }
            std::error_code next_ec;
            it.increment(next_ec);
            if (next_ec) {
                fail(next_ec);
                break;
            }
        }
    }
};

struct PlannedItem {
    fs::path source;
    FileImportItem item;
    bool clash = false;
};

fs::path numbered_destination(const fs::path& target_dir, const std::string& name, bool directory) {
    for (int n = 2; n < 10000; ++n) {
        auto candidate = target_dir / path_from_utf8(numbered_copy_name(name, directory, n));
        if (!exists_no_follow(candidate)) return candidate;
    }
    return {};
}

} // namespace

std::string numbered_copy_name(const std::string& name, bool directory, int n) {
    const std::string suffix = " (" + std::to_string(n) + ")";
    const auto dot = directory ? std::string::npos : name.rfind('.');
    if (dot == std::string::npos || dot == 0) return name + suffix;
    return name.substr(0, dot) + suffix + name.substr(dot);
}

FileImportResult import_into_directory(const fs::path& target_dir,
                                       const std::vector<fs::path>& sources,
                                       FileImportConflict conflict) {
    FileImportResult result;
    std::vector<PlannedItem> planned;
    std::vector<fs::path> seen;
    for (const auto& raw : sources) {
        const fs::path source = raw.lexically_normal();
        if (std::any_of(seen.begin(), seen.end(),
                        [&](const fs::path& other) { return other == source; })) {
            continue;
        }
        seen.push_back(source);

        PlannedItem plan;
        plan.source = source;
        plan.item.source_name = path_to_utf8(source.filename());
        plan.item.name = plan.item.source_name;
        if (!source.is_absolute() || source.filename().empty()) {
            plan.item.status = "failed";
            plan.item.reason = "invalid";
            planned.push_back(std::move(plan));
            continue;
        }
        std::error_code ec;
        const auto status = fs::status(io_path(source), ec);
        if (ec || !fs::exists(status)) {
            plan.item.status = "failed";
            plan.item.reason = "missing";
            plan.item.detail = error_text(ec);
            planned.push_back(std::move(plan));
            continue;
        }
        plan.item.directory = fs::is_directory(status);
        if (plan.item.directory && same_or_inside(target_dir, source)) {
            plan.item.status = "failed";
            plan.item.reason = "into_itself";
            planned.push_back(std::move(plan));
            continue;
        }
        plan.clash = exists_no_follow(target_dir / source.filename());
        planned.push_back(std::move(plan));
    }

    if (conflict == FileImportConflict::Ask) {
        for (const auto& plan : planned) {
            if (!plan.clash || !plan.item.status.empty()) continue;
            result.clashes.push_back(
                {plan.item.name, is_directory_follow(target_dir / plan.source.filename())});
        }
        if (!result.clashes.empty()) return result;
    }

    std::vector<fs::path> written;
    for (auto& plan : planned) {
        auto& item = plan.item;
        if (!item.status.empty()) {
            result.items.push_back(std::move(item));
            continue;
        }
        fs::path destination = target_dir / plan.source.filename();
        bool merge = false;
        if (exists_no_follow(destination)) {
            const bool from_this_batch = std::any_of(
                written.begin(), written.end(),
                [&](const fs::path& other) { return same_entry(other, destination); });
            if (!from_this_batch && conflict != FileImportConflict::KeepBoth &&
                same_entry(plan.source, destination)) {
                item.status = "skipped";
                item.reason = "same_location";
                result.items.push_back(std::move(item));
                continue;
            }
            if (from_this_batch || conflict != FileImportConflict::Replace) {
                destination = numbered_destination(target_dir, item.source_name, item.directory);
                if (destination.empty()) {
                    item.status = "failed";
                    item.reason = "io";
                    item.detail = error_text(std::make_error_code(std::errc::file_exists));
                    result.items.push_back(std::move(item));
                    continue;
                }
                item.name = path_to_utf8(destination.filename());
            } else if (is_directory_follow(destination) != item.directory) {
                item.status = "failed";
                item.reason = "type_mismatch";
                result.items.push_back(std::move(item));
                continue;
            } else {
                merge = true;
            }
        }

        TreeCopy copier;
        copier.overwrite = merge;
        copier.overwritten = &result.overwritten_files;
        if (item.directory) {
            copier.copy_tree(io_path(plan.source), io_path(destination));
        } else {
            copier.copy_file(io_path(plan.source), io_path(destination));
        }
        item.entries_failed = copier.entries_failed;
        item.links_skipped = copier.links_skipped;
        const bool landed = exists_no_follow(destination);
        if (!landed || (!item.directory && copier.entries_failed > 0)) {
            item.status = "failed";
            item.reason = "io";
            item.detail = copier.first_error;
        } else {
            item.status = "imported";
            if (copier.entries_failed > 0) item.detail = copier.first_error;
            written.push_back(destination);
        }
        result.items.push_back(std::move(item));
    }
    return result;
}

} // namespace acecode::web
