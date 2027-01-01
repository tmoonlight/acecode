#pragma once
#include "sessions.hpp"
#include "session/ask_user_question_prompter.hpp"
namespace acecode::daemon::presentation {
Json approval(const Json& payload, const std::string& cwd);
Json question(const Json& payload);
std::optional<AskUserQuestionResponse> answer(const Json& row, const Json& input);
Json review(const Json& payload);
Json message(const Json& payload);
std::string one_line(std::string text, size_t limit = 160);
// One row per call: tool_start opens it, tool_end replaces it.
Json tool_started(const Json& payload);
Json tool_finished(const Json& payload);
// Closes a turn: how long it took and what it used.
Json turn_ended(const std::string& user_message, int64_t milliseconds, int64_t ended_at, const std::string& outcome, const Json& usage);
std::string progress(const Json& payload);
bool accessible(const SessionEntry& entry, const std::string& directory);
} // namespace acecode::daemon::presentation
