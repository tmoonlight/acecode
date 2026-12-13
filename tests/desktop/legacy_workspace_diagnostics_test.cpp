#include "desktop/legacy_workspace_diagnostics.hpp"
#include "test_support/utils/state_file_fixture.hpp"
#include "utils/utf8_path.hpp"

#include <gtest/gtest.h>
#include <filesystem>
#include <fstream>

namespace acecode::desktop {
namespace {
namespace fs = std::filesystem;
using test_support::StateFileTest;

TEST_F(StateFileTest, LegacyWorkspaceScanIsReadOnlyAndHonorsStop) {
    const auto projects = fs::path(path_).parent_path() / "projects";
    const auto first = projects / "one" / "run" / "first";
    const auto marker = first / "daemon.pid";
    fs::create_directories(first);
    fs::create_directories(projects / "two" / "run" / "second");
    fs::create_directories(projects / "three");
    std::ofstream(marker) << "123";
    std::ofstream(first.parent_path() / "not-a-directory") << "ignored";

    const auto root = path_to_utf8(projects);
    EXPECT_EQ(log_legacy_workspace_run_dirs(root, {}), 2u);
    std::string contents;
    std::ifstream(marker) >> contents;
    EXPECT_EQ(contents, "123");
    EXPECT_FALSE(fs::exists(projects / "three" / "run"));

    JoiningThread worker([] {});
    worker.request_stop();
    EXPECT_EQ(log_legacy_workspace_run_dirs(root, worker.get_stop_token()), 0u);
}
} // namespace
} // namespace acecode::desktop
