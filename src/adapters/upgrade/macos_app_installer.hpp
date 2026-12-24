#pragma once

#include <filesystem>
#include <string>

namespace acecode::upgrade {

class DiagnosticLog;

// Validate a supported user or system Applications installation and
// authenticate a candidate bundle. Implemented with
// Foundation/Security.framework on macOS.
bool preflight_macos_app_update(
    const std::filesystem::path& installed_bundle,
    const std::filesystem::path& candidate_bundle,
    const std::string& expected_version,
    std::string* error = nullptr);

// Copy and re-verify the candidate beside the installed app, then exchange
// Contents without moving ACECode.app. Keep the old app as a named backup
// and attempt the reverse exchange if final validation fails.
bool install_macos_app_update(
    const std::filesystem::path& installed_bundle,
    const std::filesystem::path& candidate_bundle,
    const std::string& expected_version,
    std::filesystem::path* backup_bundle,
    std::string* error = nullptr,
    DiagnosticLog* diagnostics = nullptr);

} // namespace acecode::upgrade
