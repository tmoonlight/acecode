#pragma once

#include <cstddef>

namespace acecode {
namespace constants {

// Token estimation
constexpr int CHARS_PER_TOKEN = 4;

// Output limits
constexpr size_t MAX_BASH_OUTPUT_SIZE = 100 * 1024; // 100KB
constexpr size_t MAX_GLOB_RESULTS = 500;
constexpr size_t MAX_GREP_RESULTS = 200;

// Timeouts
constexpr int DEFAULT_IMAGE_TIMEOUT_MS = 600000;
constexpr int DEFAULT_BASH_TIMEOUT_MS = 120000; // 2 minutes

// Shared by the first-party model catalog and image generation defaults.
inline constexpr const char* ACEMODEL_API_BASE_URL = "https://ge.bigjuan.xyz/aceapi/v1";

// Daemon / web defaults
// 固定默认端口。用户可通过 config.json 的 web.port 或 daemon --port 覆盖;
// Service 模式下端口被占直接拒启,不 retry。
constexpr int DEFAULT_WEB_PORT = 12399;
constexpr int DEFAULT_HEARTBEAT_INTERVAL_MS = 2000;
constexpr int DEFAULT_HEARTBEAT_TIMEOUT_MS = 15000;
constexpr int TOKEN_BYTES = 32; // raw bytes; url-safe base64 encodes to ~43 chars

// Subdirectories under ~/.acecode/
inline constexpr const char* SUBDIR_RUN  = "run";
inline constexpr const char* SUBDIR_LOGS = "logs";

// Runtime files inside ~/.acecode/run/
inline constexpr const char* RUN_FILE_PID       = "daemon.pid";
inline constexpr const char* RUN_FILE_PORT      = "daemon.port";
inline constexpr const char* RUN_FILE_GUID      = "daemon.guid";
inline constexpr const char* RUN_FILE_HEARTBEAT = "heartbeat";
inline constexpr const char* RUN_FILE_TOKEN     = "token";
inline constexpr const char* RUN_FILE_DESKTOP_MANAGED = "desktop-managed.json";
inline constexpr const char* RUN_FILE_DESKTOP_OWNER   = "desktop-owner.json";

} // namespace constants
} // namespace acecode
