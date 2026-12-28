#pragma once
#include "sessions.hpp"
#include "session/ask_user_question_prompter.hpp"
namespace acecode::daemon::presentation {
Json approval(const Json& payload, const std::string& cwd);
Json question(const Json& payload);
std::optional<AskUserQuestionResponse> answer(const Json& row, const Json& input);
Json review(const Json& payload);
Json message(const Json& payload);
bool accessible(const SessionEntry& entry, const std::string& directory);
} // namespace acecode::daemon::presentation
