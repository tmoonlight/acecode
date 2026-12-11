#pragma once

#include "tool_executor.hpp"

namespace acecode {

// 查看会话右侧详情面板:列出用户发最近一条消息时面板里开着的页签(哪个是当前的),
// 并给出一个页签的元数据(默认当前页签)。只读元数据,不读文件 / 网页 / 终端内容,
// 结果里写明该用哪个工具读内容。数据来自消息附带的面板快照
// (session/detail_panel_context.hpp),只有网页 / 桌面版有详情面板,所以只在 daemon 注册。
ToolImpl create_detail_panel_read_tool();

} // namespace acecode
