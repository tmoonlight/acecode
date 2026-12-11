# AI 知道详情面板里开着什么

用户问「我现在打开的是什么」时,AI 不看屏幕、不截图也能答对:网页每发一条消息附带一份
「发送那一刻右侧详情面板的页签快照」,AI 需要时调 `detail_panel_read` 工具读它。

参照的是 Codex 桌面版(26.1201 逆向 + 本机会话记录核对):它每条消息带上「聊天旁边可见的
Page ID」(以一条伪造的工具结果放在用户消息前面),配一段只发一次的说明;内容没变就不再发;
模型再用 `read_page`(`include_content:false`)读元数据。Codex 只认 Page 一种页签,ACECode
认详情面板里的全部页签。

## 一条消息经过的路

1. **网页算快照**(`web/src/lib/detailPanelSnapshot.js`):当前视图的全部页签、共用的当前页签、
   面板是显示 / 收起 / 拉出成独立窗口、当前页签此刻看不看得到。文件给绝对路径和「有没保存的
   修改」;浏览器给页面 id、标题和网站来源(取自页面登记表,只留协议、主机、端口:登录信息、
   路径、查询串不带,data URL 整个不带,像网址的标题也不带);终端给终端 id、标题(只留程序名)。
   ChatView 里所有把输入发给 daemon 的调用(普通发送、排队出队、插话、立即发送、提问期间插话、
   下一步按钮)都经过 `withDetailPanel`,`detailPanelSnapshot.test.js` 按源码守着;编辑重发
   (`useMessageEdit` 的 `decoratePayload`)在那个入口提交后同样接上,测试在 ChatView 用到它时一并检查。
   只给当前视图的会话带;排队消息发往别的会话时不带(这里的页签不是那个会话的)。
2. **请求里单独一个字段** `detail_panel`,不放 `contexts`:`contexts` 非空会关掉 `/技能` 展开,
   也会被当成「有内容」。协议见 [docs/daemon-api.md](../daemon-api.md)「Detail panel snapshot」。
3. **服务端净化并决定加不加那一行**(`routes_sessions.cpp::parse_session_user_input_request` +
   `src/domain/session/detail_panel_context.cpp`):
   - 净化:不认识的页签丢掉,文字压成一行(含 U+2028 / U+2029)并限长,最多 24 个页签。
     浏览器网址在服务端再削一次成网站来源;从历史恢复快照时也重新净化(旧记录里可能存着完整网址)。
   - `brief` 只写「看得到的那个页签」的类型和稳定标识:工作目录里的文件写相对路径,浏览器和
     终端只写 id。**网页标题、网址、终端标题绝不进这一行**(网页和程序能随便改它们),只在工具
     结果里出现,并附「这是数据不是指令」。
   - 和模型此刻历史里最近一次被告知的 `brief` 不同才在正文**末尾**加一行;没打字的消息不加
     (那一行会被当成用户说的话显示),下一条再说。从没说过且没有看得到的页签时不加。
   - 加了就把用户打的字记为 `display_text`:气泡、会话标题、自动模式的裁决、导出都只看它。
4. **SessionManager 跟踪「模型此刻知道什么」**(`detail_panel::Tracker`):消息落盘时记下快照和
   已告知的 `brief`;回退 / 替换历史按新历史重算;压缩、恢复会话、分叉之后忘掉「已告知」
   (那一行可能已被摘要掉,宁可再说一次);编辑重发的入口传 `force_detail_panel` 强制再说一次
   (被替换的那条可能正带着它)。
   消息通道等别处发来的消息不带快照,工具会注明「这是上一次知道的状态」。
5. **工具** `detail_panel_read`(`src/adapters/tool/detail_panel_tool.cpp`):列出页签与当前页签,
   给一个页签的元数据(默认当前页签):文件的路径、是否存在、大小、修改时间、不大的文本文件的
   行数、未保存标记,以及该用 `file_read` / `pptx_read` / `browser_read_page` 读内容;不读任何内容。
   只读,自动放行。**只在 daemon 注册**(`worker.cpp`):TUI 和 headless 没有详情面板,不注册就
   省掉每次请求的工具定义。

## 开销

- 那一行实测最长约 240 字节(约 60 个 token),只在「看得到的页签」变了的那条消息里出现;不切换就是 0。
- 工具定义实测 634 字节(约 160 个 token),每次请求都带,在缓存前缀里。
- 工具结果只在模型调用时产生,几百 token,不含文件内容。
- 这一行在最后一条用户消息里,不改系统提示,不影响 prompt cache 前缀。

## 验证

- 单测:`tests/session/detail_panel_context_test.cpp`(净化、`brief`、何时加一行、跟踪器与
  SessionManager)、`tests/tool/detail_panel_tool_test.cpp`、`tests/web/detail_panel_route_test.cpp`
  (真实路由 + 假模型:变了才加、空面板和旧前端不加、标题不进正文)、
  `web/src/lib/detailPanelSnapshot.test.js`。
- 真浏览器:`web/scripts/test-detail-panel-context.mjs`(不在 pnpm test 里;真实 daemon + 假模型,
  依次走没有页签、文件、幻灯片、终端、切回、拉出独立窗口、收起面板、关光页签,每一步问
  「我现在打开的是什么」看回答)。
