#pragma once

#include "migration_types.hpp"

#include <string>

namespace acecode::migration {

// 只看目录在不在,不读内容;设置页卡片用。
bool source_detected(const std::string& source, const MigrationEnvironment& env, std::string* root = nullptr);

// 扫描一个来源的全部迁移项。reuse_external_skills = config.skills.reuse_opencode:
// 打开时 ACECode 已经直接读 Claude / OpenCode / ~/.agents 的技能和命令,这些项只显示「已生效」。
MigrationScan scan_migration_source(const std::string& source,
                                    const MigrationEnvironment& env,
                                    const MigrationTargetState& target,
                                    bool reuse_external_skills,
                                    const ScanOptions& options = {});

} // namespace acecode::migration
