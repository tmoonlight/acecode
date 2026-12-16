#pragma once

// OpenCode 2.x 的会话表(session_v2 / session_message / session_part)。
// 2.x 首次启动会把 1.x 的 session / message / part 搬进新表并保留旧行,
// 所以只要有 session_v2 就只读新表,旧表的行是同一批会话的旧副本。

#include "llm/llm_provider.hpp"
#include "opencode_import.hpp"

#include <string>
#include <vector>

struct sqlite3;

namespace acecode::opencode_v2 {

bool is_v2_schema(sqlite3* db);

// skip_children:子代理会话(parent_id 非空)不列出。
std::vector<OpencodeSourceSession> query_sessions(sqlite3* db,
                                                  const std::string& database_path,
                                                  const std::string& source_identity,
                                                  bool skip_children);

std::vector<ChatMessage> convert_messages(sqlite3* db, const OpencodeSourceSession& source);

} // namespace acecode::opencode_v2
