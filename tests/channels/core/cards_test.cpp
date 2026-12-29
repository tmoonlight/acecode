#include <gtest/gtest.h>

#include "channels/core/cards.hpp"
#include "channels/core/commands.hpp"
#include "llm/inline_visual_blocks.hpp"

// channels/core/cards:富消息卡片的拼装、卡片簿与流式草稿的可见文本(纯逻辑)。
// 协议见 docs/channel-platform-plugin.md「Rich messages」。

namespace acecode::channels::core {
namespace {

// 场景:模型逐字写出一段普通文字。
// 期望:可见文本就是原文;末尾残缺的多字节字(「好」只收到前两个字节)先不发。
TEST(ChannelCards, StreamVisibleTextKeepsPlainTextAndHoldsIncompleteCharacter) {
    EXPECT_EQ(stream_visible_text("你好,世界"), "你好,世界");
    const std::string partial = std::string("你") + std::string("\xE5\xA5", 2);  // 「好」的前两个字节
    EXPECT_EQ(stream_visible_text(partial), "你");
}

// 场景:写到一半的最后一行可能是代码块围栏(``` 或缩进三格内的 ~~~),也可能只是几个空格。
// 期望:这一行先不发——如果它后来成了 ```visual 的开头,已发出的部分会对不上定稿;
// 换行之后的普通文字照常发。
TEST(ChannelCards, StreamVisibleTextHoldsBackAPossibleFenceLine) {
    EXPECT_EQ(stream_visible_text("说明:\n``"), "说明:\n");
    EXPECT_EQ(stream_visible_text("说明:\n  ~~"), "说明:\n");
    EXPECT_EQ(stream_visible_text("说明:\n   "), "说明:\n");
    EXPECT_EQ(stream_visible_text("说明:\n普通文字"), "说明:\n普通文字");
}

// 场景:回复里有一段 ```visual 图表:先写到一半(还没闭合),再写完并接着写正文。
// 期望:没闭合时从围栏那一行起都不发;闭合后整块换成占位行,和定稿里的样子一致,
// 而且之前发出的部分始终是之后可见文本的开头。
TEST(ChannelCards, StreamVisibleTextReplacesVisualBlocksLikeTheFinalText) {
    const std::string open = "图如下:\n```visual\n<svg></svg>\n";
    const auto before = stream_visible_text(open);
    EXPECT_EQ(before, "图如下:\n");
    const std::string closed = open + "```\n后面的说明";
    const auto after = stream_visible_text(closed);
    EXPECT_EQ(after, replace_inline_visual_blocks(closed, kInlineVisualPlaceholder));
    EXPECT_EQ(after.compare(0, before.size(), before), 0);
    EXPECT_EQ(after.find("<svg>"), std::string::npos);
}

// 图片由定稿发送。图块闭合后仍要挡住后文，避免草稿把后文提前显示在图片上方。
TEST(ChannelCards, StreamVisibleTextStopsAtTheFirstImage) {
    const std::string open = "流程:\n```mermaid\ngraph TD; A-->B\n";
    const auto before = stream_visible_text(open, true);
    EXPECT_EQ(before, "流程:\n");
    const std::string closed = open + "```\n中间\n```visual\n<svg></svg>\n```\n结尾";
    const auto after = stream_visible_text(closed, true);
    EXPECT_EQ(after, before);
    EXPECT_TRUE(stream_visible_text("~~~visual\n<svg/>\n~~~\n后文", true).empty());
    EXPECT_EQ(stream_visible_text("正文里的 [图 1]\n```text\n```visual\n```\n结尾", true),
              "正文里的 [图 1]\n```text\n```visual\n```\n结尾");
    // 不收图片的插件照旧:mermaid 原样,visual 换占位行。
    EXPECT_NE(stream_visible_text(closed).find("graph TD"), std::string::npos);
}

// 场景:计算流式片段的位置(offset 按 Unicode 码点计)。
// 期望:中文一个字算 1,与 Python len() 一致。
TEST(ChannelCards, CodepointsCountCharactersNotBytes) {
    EXPECT_EQ(utf8_codepoints("ab你好"), 4u);
    EXPECT_EQ(utf8_codepoints(""), 0u);
}

// 场景:权限请求做成卡片。
// 期望:带固定标识 card/1、随机 id、请求编号;两个按钮分别是 /approve 与 /deny 该编号;
// 兜底文字原样保存(没有卡片能力的平台收到的就是它)。
TEST(ChannelCards, PermissionCardCarriesCommandsAndFallback) {
    const auto card = permission_card("7", "bash", "{\"command\":\"ls\"}", "原来的提示");
    EXPECT_EQ(card.value("acecode", ""), "card/1");
    EXPECT_EQ(card.value("type", ""), "permission");
    EXPECT_EQ(card.value("id", "").rfind("c_", 0), 0u);
    EXPECT_EQ(card.value("fallback_text", ""), "原来的提示");
    ASSERT_EQ(card["actions"].size(), 2u);
    EXPECT_EQ(card["actions"][0].value("command", ""), "/approve 7");
    EXPECT_EQ(card["actions"][1].value("command", ""), "/deny 7");
    EXPECT_NE(card.value("body", "").find("```"), std::string::npos);
    // 每张卡片的 id 都不同。
    EXPECT_NE(permission_card("7", "bash", "", "x").value("id", ""), card.value("id", ""));
}

// 场景:AskUserQuestion 的第 2 题(单选,带倒计时)与一道多选题。
// 期望:单选每个选项一个 /aq 序号按钮,第 2 题起多一个「上一题」,最后是取消;多选题不给逐个按钮
// (由 IM 把勾选的序号用逗号连起来接在 /aq 后面),answer 写明前缀与分隔符;剩余秒数换成到期时刻。
TEST(ChannelCards, QuestionCardDescribesHowToAnswer) {
    const nlohmann::json prompt{{"request_id", "q1"},
                                {"index", 2},
                                {"total", 3},
                                {"header", "部署"},
                                {"text", "部署到哪?"},
                                {"options", {{{"label", "测试"}, {"description", ""}}, {{"label", "正式"}, {"description", "慎重"}}}},
                                {"multi_select", false},
                                {"remaining_s", 30}};
    const auto card = question_card(prompt, "兜底", 1000);
    EXPECT_EQ(card["type"], "question_single");
    EXPECT_EQ(card["multi_select"], false);
    EXPECT_EQ(card.value("request_id", ""), "q1");
    EXPECT_EQ(card.value("index", 0), 2);
    EXPECT_EQ(card.value("expires_at_ms", 0LL), 31000LL);
    ASSERT_EQ(card["options"].size(), 2u);
    EXPECT_EQ(card["options"][1].value("value", ""), "2");
    std::vector<std::string> commands;
    for (const auto& action : card["actions"]) commands.push_back(action.value("command", ""));
    EXPECT_EQ(commands, (std::vector<std::string>{"/aq 1", "/aq 2", "/aq --back", "/aq --cancel"}));
    EXPECT_EQ(card["answer"].value("prefix", ""), "/aq ");

    auto multi = prompt;
    multi["multi_select"] = true;
    multi["index"] = 1;
    const auto multi_card = question_card(multi, "兜底", 1000);
    EXPECT_EQ(multi_card["type"], "question_multi");
    EXPECT_EQ(multi_card["multi_select"], true);
    ASSERT_EQ(multi_card["actions"].size(), 1u);
    EXPECT_EQ(multi_card["actions"][0].value("command", ""), "/aq --cancel");
    EXPECT_EQ(multi_card["answer"].value("separator", ""), ",");
}

// 场景:task_complete 带了「下一步」问题与两个按钮;另一次只有总结。
// 期望:前者是 next_step 卡片,按钮按下发的就是按钮文字;后者不做卡片(照旧当助手正文发)。
TEST(ChannelCards, NextStepCardOnlyWhenThereIsAQuestion) {
    const auto card = next_step_card(
        R"({"summary":"改完了。","ask":"现在提交吗?","actions":[{"label":"提交"},{"label":"先不"}]})", "兜底");
    ASSERT_TRUE(card.is_object());
    EXPECT_EQ(card.value("ask", ""), "现在提交吗?");
    ASSERT_EQ(card["actions"].size(), 2u);
    EXPECT_EQ(card["actions"][0].value("command", ""), "提交");
    EXPECT_TRUE(next_step_card(R"({"summary":"改完了。"})", "兜底").is_null());
}

// 场景:102 个会话的列表分两页,看第 2 页。
// 期望:list 卡片只含第 101、102 条(编号跨页连续),带「上一页」按钮(/more 1)、没有「下一页」;
// 兜底文字与以前的分页文字(render_page)完全相同。
TEST(ChannelCards, PagedListCardShowsOnlyThatPage) {
    std::vector<std::string> rows;
    CardList list;
    list.title = "可切换的会话";
    for (int i = 1; i <= 102; ++i) {
        rows.push_back("会话 " + std::to_string(i));
        CardListItem item;
        item.title = "会话 " + std::to_string(i);
        list.items.push_back(item);
    }
    const auto output = paginate_rows(list.title, rows);
    ASSERT_EQ(output.pages.size(), 2u);
    const auto first = paged_card(output, 1, list);
    ASSERT_EQ(first["items"].size(), 100u);
    EXPECT_EQ(first["items"].back()["index"], 100);
    EXPECT_EQ(first["actions"][0]["command"], "/more 2");
    const auto card = paged_card(output, 2, list);
    EXPECT_EQ(card.value("type", ""), "list");
    EXPECT_EQ(card.value("fallback_text", ""), render_page(output, 2));
    ASSERT_EQ(card["items"].size(), 2u);
    EXPECT_EQ(card["items"][0].value("index", 0), 101);
    ASSERT_EQ(card["actions"].size(), 1u);
    EXPECT_EQ(card["actions"][0].value("command", ""), "/more 1");

    // 没有列表的长文本:notice 卡片,正文是这一页。
    const auto text = paginate_text({}, "第一行\n第二行");
    const auto notice = paged_card(text, 1, {});
    EXPECT_EQ(notice.value("type", ""), "notice");
    EXPECT_EQ(notice.value("body", ""), "第一行\n第二行");
}

// 场景:卡片簿按 tag 成批关闭,超出容量时挤掉最旧的。
// 期望:关闭只返回原本开着的卡片;被挤掉的卡片查不到(按失效处理)。
TEST(ChannelCards, CardBookClosesByTagAndForgetsOldest) {
    CardBook book(2);
    const auto a = notice_card("a"), b = notice_card("b"), c = notice_card("c");
    book.add(a, "list");
    book.add(b, "list");
    EXPECT_EQ(book.close_tag("list").size(), 2u);
    EXPECT_TRUE(book.close_tag("list").empty());
    EXPECT_FALSE(book.find(a.value("id", ""))->open);
    book.add(c, "q:r1:1");
    EXPECT_FALSE(book.find(a.value("id", "")).has_value());
    EXPECT_EQ(book.close_tag_prefix("q:r1:").size(), 1u);
}

// 无卡片能力的平台收到的完整文字帮助，覆盖简写、参数和权限提示。
TEST(ChannelCards, HelpTextIncludesAllCommands) {
    const std::string expected =
        "可用命令(括号内是简写):\n"
        "【会话】\n"
        "/status(/st) 当前会话、模型和待处理事项\n"
        "/stop(/x) 停止当前回合\n"
        "/workspaces(/w) [关键词|页码] 列出或搜索工作区\n"
        "/new(/n) [工作区编号|名称] 新建会话\n"
        "/sessions(/s) [关键词|页码] 列出或搜索可切换的会话\n"
        "/resume(/r) <编号|会话 ID> 切换会话\n"
        "/history(/hi) [轮数] 回看当前会话最近几轮(默认 1 轮,最新的在前)\n"
        "@ref(@r) [关键词|页码] 列出可引用的会话;之后在消息里写 @编号 引用它的上下文\n"
        "/more(/mr) [页码] 翻看上一条列表或长回复的下一页\n"
        "【执行】\n"
        "/turn(/t) <补充说明> 把补充说明加入正在执行的回合\n"
        "/btw(/b) <问题> 基于当前上下文旁问,不影响回合\n"
        "/compact(/c) 压缩对话上下文\n"
        "/init(/i) 分析项目并生成 AGENTS.md\n"
        "/goal(/g) [目标|pause|resume|clear] 查看或设置线程目标\n"
        "/plan(/p) [任务] 进入计划模式\n"
        "/swarm(/sw) [star|mesh|off] 查看或切换蜂群模式\n"
        "/skills(/sk) [关键词|页码] 列出可用技能,发送 /技能名 使用\n"
        "【设置】\n"
        "/model(/m) [名称] 查看或切换模型\n"
        "/mode(/pm) [default|auto|yolo] 查看或切换权限模式\n"
        "/yolo(/y) 切换到完全访问权限\n"
        "/effort(/e) [档位|default] 查看或切换思考深度\n"
        "/sandbox(/sb) [on|off] 查看或开关命令沙盒\n"
        "/memory(/me) [list|view|forget|flush|on|off] 管理记忆\n"
        "/lsp(/l) 语言服务器状态\n"
        "/verbose(/v) [on|off] 每一步的回复都发,或只发最后一条\n"
        "【确认】\n"
        "/approve(/a) <编号>、/deny(/d) <编号> 处理权限请求\n"
        "/aq(/q) <序号|答案> 回答提问\n"
        "其它文字会直接发给当前会话。";
    EXPECT_EQ(texts::help(true), expected);
    EXPECT_EQ(texts::help(false),
              expected + "\n(你只能在自己创建的会话之间切换和引用。只有机主可以查询或指定工作区、管理记忆、使用 /verbose。)");
}

// 场景:装了插件后发 /help。一条命令带参数提示,一条技能的说明有换行且很长。
// 期望:【插件】排在【确认】之后、结尾那句之前;说明折成一行并截到 60 个字;其余文字一字不变。
TEST(ChannelCards, HelpTextAppendsPluginCommands) {
    std::string long_text = "第一行\n第二行";
    for (int i = 0; i < 80; ++i) long_text += "长";
    const auto text = texts::help(true, {{"demo:fix", "<文件> [说明]", "修一个文件"}, {"demo:review", "", long_text}});
    const auto plain = texts::help(true);
    const std::string tail = "其它文字会直接发给当前会话。";
    const auto head = plain.substr(0, plain.size() - tail.size());
    ASSERT_EQ(text.rfind(head, 0), 0u);
    EXPECT_NE(text.find("/aq(/q) <序号|答案> 回答提问\n【插件】\n/demo:fix <文件> [说明] 修一个文件\n"
                        "/demo:review 第一行 第二行"),
              std::string::npos);
    EXPECT_NE(text.find("…\n" + tail), std::string::npos);
    EXPECT_EQ(text.find("/sk 查看"), std::string::npos);
    // 非机主看到同一组,说明仍在最后。
    EXPECT_NE(texts::help(false, {{"demo:fix", "", ""}}).find("【插件】\n/demo:fix\n" + tail + "\n(你只能"),
              std::string::npos);
}

// 场景:插件带来的指令比 /help 的上限多 3 条。
// 期望:只列前 kMaxHelpPluginCommands 条,并说明还有几条、去哪里看;正好等于上限时不出现这句。
TEST(ChannelCards, HelpTextCapsPluginCommands) {
    std::vector<PluginCommandEntry> commands;
    for (std::size_t i = 0; i < kMaxHelpPluginCommands + 3; ++i)
        commands.push_back({"demo:c" + std::to_string(100 + i), "", "说明"});
    const auto text = texts::help(true, commands);
    EXPECT_NE(text.find("/demo:c" + std::to_string(100 + kMaxHelpPluginCommands - 1)), std::string::npos);
    EXPECT_EQ(text.find("/demo:c" + std::to_string(100 + kMaxHelpPluginCommands)), std::string::npos);
    EXPECT_NE(text.find("还有 3 条插件指令,在会话里发送 /sk 查看。"), std::string::npos);
    commands.resize(kMaxHelpPluginCommands);
    EXPECT_EQ(texts::help(true, commands).find("条插件指令"), std::string::npos);
}

// 场景:交给插件的命令表(set_commands)。
// 期望:第一条是 /help;要参数的命令(/resume)用 fill 放进输入框,不要参数的(/status)用 command 直接发。
TEST(ChannelCards, CommandMenuJsonMarksCommandsThatNeedArguments) {
    const auto commands = command_menu_json();
    ASSERT_FALSE(commands.empty());
    EXPECT_EQ(commands[0].value("name", ""), "/help");
    bool resume = false, status = false;
    for (const auto& item : commands) {
        if (item.value("name", "") == "/resume") resume = item.value("fill", "") == "/resume ";
        if (item.value("name", "") == "/status") status = item.value("command", "") == "/status" && !item.contains("fill");
    }
    EXPECT_TRUE(resume);
    EXPECT_TRUE(status);
}

// 场景:装了插件后交给连接程序的命令表;另外插件指令多到超过上限。
// 期望:插件指令排在最后、归「插件」一组,没有简写,一律用 fill 放进输入框;内置命令一条不少;
// 超过上限的部分不带(表太大整帧会被丢掉,连内置命令的补全都没有)。
TEST(ChannelCards, CommandMenuJsonAppendsPluginCommands) {
    const auto plain = command_menu_json();
    const auto commands = command_menu_json({{"demo:fix", "<文件>", "修一个\n文件"}});
    ASSERT_EQ(commands.size(), plain.size() + 1);
    for (std::size_t i = 0; i < plain.size(); ++i) EXPECT_EQ(commands[i], plain[i]);
    EXPECT_EQ(commands.back(), (nlohmann::json{{"name", "/demo:fix"},
                                               {"short", ""},
                                               {"args", "<文件>"},
                                               {"description", "修一个 文件"},
                                               {"group", "插件"},
                                               {"fill", "/demo:fix "}}));
    EXPECT_EQ(command_menu_json(std::vector<PluginCommandEntry>(kMaxMenuPluginCommands + 5, {"demo:x", "", ""})).size(),
              plain.size() + kMaxMenuPluginCommands);
}

} // namespace
} // namespace acecode::channels::core
