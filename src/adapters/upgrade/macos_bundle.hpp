#pragma once

#include <filesystem>
#include <optional>
#include <string>

namespace acecode::upgrade {

// Owns only newly created update directories. Destruction removes empty
// containers, never application copies needed by a running process or rollback.
class MacosAppUpdateWorkspace {
public:
    explicit MacosAppUpdateWorkspace(std::filesystem::path root);
    ~MacosAppUpdateWorkspace();
    MacosAppUpdateWorkspace(const MacosAppUpdateWorkspace&) = delete;
    MacosAppUpdateWorkspace& operator=(const MacosAppUpdateWorkspace&) = delete;

    bool create(std::string* error = nullptr);
    // Holds the verified candidate until the exchange, then the old app.
    std::filesystem::path previous_bundle() const;
#ifdef __APPLE__
    // Used for both commit and rollback. The caller authenticates the payload.
    bool exchange_contents(const std::filesystem::path& installed,
                           std::string* error = nullptr) const;
#endif

private:
    std::filesystem::path root_;
    bool owns_root_ = false;
};

// Require an absolute, canonical, real ACECode.app and parent; reject App
// Translocation, update copies and bundles nested in another application.
// Does not check trust.
bool macos_app_install_path_is_safe(
    const std::filesystem::path& bundle,
    std::string* error = nullptr);

// Recognize renamed .app bundles too, so the install path check can reject
// them before the standalone CLI updater writes into Contents/MacOS.
std::optional<std::filesystem::path> macos_app_bundle_from_executable(
    const std::filesystem::path& executable);

// Locate one structurally complete ACECode.app at the staging root or inside
// one top-level package directory. The native signature verifier remains the
// authority for whether the returned bundle is trusted.
std::optional<std::filesystem::path> find_staged_macos_app_bundle(
    const std::filesystem::path& staging_dir,
    std::string* error = nullptr);

} // namespace acecode::upgrade
