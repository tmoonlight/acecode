#pragma once

// 邮箱里的后台任务通知在写进历史之前补上投递信息(tool/background_notice.hpp)。
// 不是后台任务通知的邮件原样不动。

#include "llm/llm_provider.hpp"

namespace acecode::agent {

class AgentMailbox;

void complete_notice_mail(UserInput& input, const AgentMailbox& mailbox, bool recorded);

} // namespace acecode::agent
