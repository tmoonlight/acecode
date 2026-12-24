#include "macos_bundle.hpp"

#include "utils/encoding.hpp"
#include "utils/text.hpp"
#ifdef __APPLE__
#include "platform/process/unique_resources.hpp"
#endif

#include <cerrno>
#include <utility>
#include <vector>

#ifndef _WIN32
#include <sys/stat.h>
#endif
#ifdef __APPLE__
#include <fcntl.h>
#include <stdio.h>
#endif

namespace fs = std::filesystem;

namespace acecode::upgrade {
namespace {

bool is_real_directory(const fs::path& path) {
    std::error_code ec;
    const fs::file_status status = fs::symlink_status(path, ec);
    return !ec && fs::is_directory(status);
}

bool is_real_regular_file(const fs::path& path) {
    std::error_code ec;
    const fs::file_status status = fs::symlink_status(path, ec);
    return !ec && fs::is_regular_file(status);
}

bool is_complete_bundle_layout(const fs::path& bundle) {
    return bundle.filename() == "ACECode.app" &&
           is_real_directory(bundle) &&
           is_real_directory(bundle / "Contents") &&
           is_real_directory(bundle / "Contents" / "MacOS") &&
           is_real_regular_file(bundle / "Contents" / "Info.plist") &&
           is_real_regular_file(bundle / "Contents" / "MacOS" / "ACECode") &&
           is_real_regular_file(bundle / "Contents" / "MacOS" / "acecode-daemon");
}

} // namespace

MacosAppUpdateWorkspace::MacosAppUpdateWorkspace(fs::path root)
    : root_(std::move(root)) {}

MacosAppUpdateWorkspace::~MacosAppUpdateWorkspace() {
    if (!owns_root_) return;
    // remove (not remove_all) deliberately leaves every nonempty directory.
    for (const auto& directory : {previous_bundle().parent_path(), root_}) {
        std::error_code ec;
        if (is_real_directory(directory)) fs::remove(directory, ec);
    }
}

fs::path MacosAppUpdateWorkspace::previous_bundle() const {
    return root_ / "previous" / "ACECode.app";
}

#ifdef __APPLE__
bool MacosAppUpdateWorkspace::exchange_contents(const fs::path& installed,
                                                std::string* error) const {
    if (!owns_root_ || installed.parent_path() != root_.parent_path() ||
        !macos_app_install_path_is_safe(installed)) {
        if (error) *error = "unsafe macOS application exchange paths";
        return false;
    }
    // Dock bookmarks refer to the directory itself. Anchor both ends before
    // swapping only the signed payload, never the installed .app directory.
    const auto open_bundle = [](const fs::path& path) {
        return platform::UniqueFd(::open(path.c_str(),
            O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC));
    };
    const auto app = open_bundle(installed);
    const auto peer = open_bundle(previous_bundle());
    const auto has_contents = [](int fd) {
        struct stat info{};
        return ::fstatat(fd, "Contents", &info, AT_SYMLINK_NOFOLLOW) == 0 &&
               S_ISDIR(info.st_mode);
    };
    if (!app || !peer || !has_contents(app.get()) || !has_contents(peer.get())) {
        if (error) *error = "both ACECode.app bundles must have real Contents directories";
        return false;
    }
    if (::renameatx_np(app.get(), "Contents", peer.get(), "Contents", RENAME_SWAP) != 0) {
        const std::error_code ec(errno, std::generic_category());
        if (error) *error = "cannot exchange ACECode.app contents: " +
            ensure_utf8(ec.message()) + "; install manually in a writable location";
        return false;
    }
    return true;
}
#endif

bool MacosAppUpdateWorkspace::create(std::string* error) {
    if (owns_root_) {
        if (error) *error = "macOS update directory is already in use";
        return false;
    }
    for (const auto& directory : {root_, previous_bundle().parent_path()}) {
        std::error_code ec;
#ifdef _WIN32
        const bool created = fs::create_directory(directory, ec);
#else
        // Atomically require a new private directory; never adopt a preexisting
        // directory or follow a symlink at the selected update root.
        const bool created = ::mkdir(directory.c_str(), S_IRWXU) == 0;
        if (!created) ec = std::error_code(errno, std::generic_category());
#endif
        if (!created) {
            if (error) *error = "cannot create private macOS update directory: " +
                directory.u8string() + ": " +
                (ec ? ensure_utf8(ec.message()) : "path already exists");
            return false;
        }
        if (directory == root_) owns_root_ = true;
    }
    return true;
}

bool macos_app_install_path_is_safe(const fs::path& bundle, std::string* error) {
    auto reject = [&]() {
        if (error) *error = "macOS self-update requires an absolute real ACECode.app "
            "with a real parent, outside App Translocation, update copies and other app bundles";
        return false;
    };
    if (!bundle.is_absolute() || bundle != bundle.lexically_normal() ||
        bundle.filename() != "ACECode.app") return reject();
    for (const auto& component : bundle.parent_path()) {
        const auto name = utils::ascii_lower(component.string());
        if (name == "apptranslocation" || name.rfind(".acecode-update-", 0) == 0 ||
            name.rfind(".acecode_update_", 0) == 0 ||
            name.rfind(".acecode-stage-", 0) == 0 ||
            fs::path(name).extension() == ".app") return reject();
    }
    std::error_code ec;
    if (!is_real_directory(bundle) || !is_real_directory(bundle.parent_path()) ||
        fs::canonical(bundle, ec) != bundle || ec) return reject();
    return true;
}

std::optional<fs::path> macos_app_bundle_from_executable(
    const fs::path& executable) {
    const auto generic = executable.generic_string();
    if (generic.empty() || generic.front() != '/') return std::nullopt;

    const fs::path normalized = executable.lexically_normal();
    if (normalized.filename() != "acecode-daemon") return std::nullopt;

    const fs::path macos_dir = normalized.parent_path();
    const fs::path contents_dir = macos_dir.parent_path();
    const fs::path app_dir = contents_dir.parent_path();
    if (macos_dir.filename() != "MacOS" ||
        contents_dir.filename() != "Contents" ||
        utils::ascii_lower(app_dir.extension().string()) != ".app") {
        return std::nullopt;
    }
    return app_dir;
}

std::optional<fs::path> find_staged_macos_app_bundle(
    const fs::path& staging_dir,
    std::string* error) {
    std::error_code ec;
    const fs::file_status staging_status = fs::symlink_status(staging_dir, ec);
    if (ec || !fs::is_directory(staging_status)) {
        if (error) *error = "macOS update staging directory is missing or unsafe";
        return std::nullopt;
    }

    const fs::path direct = staging_dir / "ACECode.app";
    if (is_complete_bundle_layout(direct)) return direct;

    std::vector<fs::path> top_level;
    for (fs::directory_iterator it(staging_dir, ec), end; !ec && it != end; ++it) {
        top_level.push_back(it->path());
    }
    if (ec) {
        if (error) {
            *error = "failed to inspect macOS update staging directory: " +
                     ensure_utf8(ec.message());
        }
        return std::nullopt;
    }
    if (top_level.size() == 1 && is_real_directory(top_level.front())) {
        const fs::path nested = top_level.front() / "ACECode.app";
        if (is_complete_bundle_layout(nested)) return nested;
    }

    if (error) {
        *error = "staged macOS update must contain one complete ACECode.app bundle";
    }
    return std::nullopt;
}

} // namespace acecode::upgrade
