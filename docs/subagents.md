# 子代理(Subagent)体系

实现参考文档 — 覆盖 `spawn_subagent` / `wait_subagent` 工具、Web「后台任务」面板与 TUI 支持。
蜂群模式分两种:**星型**(本文 1–8 节,`spawn_subagent`)与**网状**(第 9 节,`agent_*`,复刻 Codex
Multi-Agent V2,openspec `add-mesh-swarm-mode`)。
对应提交:`dd10b15`(工具内核,daemon)→ `2c20b5b`(Web 后台任务面板 + parent 持久化)→ `35b986f`(TUI 支持)。

## 采样参数

`spawn_subagent` 和网状蜂群的 `agent_spawn` 都接受可选 `sampling`：

```json
{"sampling":{"temperature":0.3,"top_p":0.95,"top_k":20,"min_p":0}}
```

四个字段分别覆盖，优先级为：本次发起参数 > 所选专家（成员）预设 > 模型设置。
未传、`null` 或 `{}` 表示不增加覆盖；字段为 `null` 也表示继承。数值 `0` 不等于空值。
普通子任务不额外继承父会话的显式采样覆盖，`fork_turns` 只控制历史继承。
显式覆盖保存到子会话 metadata，恢复、模型重载和后续模型切换时继续使用。

专家编辑器的“采样参数”可保存这些预设。团队设置提供默认值，被引用专家的预设优先；
子任务仍可逐字段覆盖。旧专家包无需迁移。不受支持的 provider/protocol、错误类型和越界值
会在启动前报错；例如 Responses 协议不接受 `top_k`、`min_p`。

## 1. 设计概览

参照 Claude Code 的 Task 工具语义,落在 ACECode 自己的多会话基建上:

- **子代理 = SessionRegistry 里的一个普通会话**:独立 SessionManager / AgentLoop /
  PermissionManager / SessionModelBinding,上下文与父会话完全隔离。没有为子代理发明新的执行容器。
- **父上下文只吃回最终答复**:`wait=true` 时父会话阻塞至子会话本轮结束,把最后一条非空
  assistant 消息带回;子会话的中间过程(工具调用、流式输出)一个 token 都不进父上下文。
- **持久化归属**:子会话 meta 记录 `parent_session_id`(空省略,老 meta 向后兼容)。
  这让「子会话不进常规会话列表、只出现在父会话的后台任务面板」在 daemon 重启后依然成立,
  也让深度限制在 resume 后继续生效。
- **深度限制**:子代理不能再派生(`SessionEntry::subagent_depth`,resume 时从
  `meta.parent_session_id` 非空恢复为 1)。防递归失控。
- **UI 归属主会话**:子会话不出现在侧栏 / 全局搜索;Web 在主会话标题栏挂「后台任务」
  面板,TUI 在右侧 sidebar 显示运行中任务。权限确认 / AskUserQuestion 冒泡到主会话 UI
  回答,答案按 `session_id` 路由回子会话。

## 2. 工具语义

### spawn_subagent

| 参数 | 说明 |
|---|---|
| `prompt`(必填) | 子会话的首条用户消息。以 `/` 开头时按子会话 cwd 走 `try_expand_skill_command`(与 Web 输入框同一套 skill 命令展开),原文存 `display_text` |
| `wait`(默认 true) | true:阻塞至子会话本轮结束,返回最终答复(等待中用户插话 / 点「转到后台」会让它转入后台);false:立即返回 `session_id`,子会话交给父会话的后台任务登记表,结束时自动通知父会话(见 docs/background-tasks.md) |
| `model` | 可选 saved_models 名称;缺省或空值继承父会话当前模型,显式值优先;无父模型状态时沿用配置默认值 |
| `timeout_seconds` | 可选等待上限;0/缺省 = 无限(父会话 abort 仍可打断) |

- `is_read_only = true`:spawn 本身自动放行不弹确认;子会话内部的危险操作由子会话自己的
  PermissionManager 把关(权限模式继承父会话)。
- 子会话继承父会话的 cwd 与权限模式。父会话不在 registry(TUI 主会话)时,权限模式经
  `SubagentToolDeps::fallback_permissions` 继承。
- 模型继承读取 `ToolContext::session_manager` 的当前 saved model,适用于 daemon、TUI 和
  headless;父会话切换模型后,后续子会话使用新选择。专家成员绑定不改变模型选择优先级。
- **继承父会话的隔离**(fix-subagent-write-boundary):父会话在 worktree 里时,子会话共享
  同一个 worktree —— `SessionOptions::inherited_worktree` 进子会话 meta
  (`worktree_session.inherited=true`,resume 照常恢复),AgentLoop cwd 切进 worktree,而
  `entry->cwd` 取父会话进 worktree 前的 workspace cwd(与父会话同 project dir,后台任务
  面板扫盘找得到已结束的子任务)。父会话是 LOOP 运行时,子会话继承 `loop_execution` /
  loop_id / run_id / `<loop-execution>` 系统上下文。`ToolContext::write_root` 一并透传。子会话
  的系统提示写明 worktree 归父会话所有;`EnterWorktree` / `ExitWorktree` 对继承者一律拒绝。
- **写边界**:`AgentLoop::write_root()` 非空(会话 worktree > LOOP 策略 > 继承的根)时,Yolo
  不再免除路径校验 —— 写工具指向边界之外报 `Write boundary blocked`,bash 里可证明的写
  目标同样被拦(`permissions/shell_write_guard.hpp`);file_read 与只读工具仍可读任何位置;
  dangerous 模式整体放行。曾经这条边界只挂在 LOOP 主会话上,子会话继承了 Yolo 却不继承
  LOOP 身份,于是"起了 worktree 但子代理在主 checkout 里改东西"。
- **主 checkout 监视**(事后兜底):父会话在 worktree 里时,spawn 记下主 checkout 的
  `git status --porcelain` 快照(`SessionEntry::workspace_watch_*`),wait 结束后比对,
  worktree 之外新出现的路径附在结果末尾(`WARNING: the main checkout ... changed`,
  `metadata.workspace_touched`),兜住 `cd 主仓 && node fix.js` 这类工具层守卫抓不到的
  写入。并发子会话共享主 checkout,只能说"运行期间出现",不能断言是谁写的;基线随之
  前移,再次 wait 只报新增。
- 成功 spawn 后调用 `SubagentToolDeps::on_spawn(child_id, prompt)`(TUI 用它登记任务并
  订阅子会话事件;daemon 留空)。
- 工具结果 `metadata.subagent_session_id` 随 `tool_end` 事件透传到前端(Web 靠它即时发现新任务)。

### wait_subagent

`wait_subagent(session_id, timeout_seconds?)`:等待某个已点火的子会话空闲并取回其**最新**
答复(baseline=0,不要求本次调用后新产生)。配合 `spawn(wait=false)` 做并行 fan-out 再逐个 join。

### 等待判定(wait_for_subagent,250ms 轮询)

- `send_input` 是异步入队,只看 `!is_busy()` 会在"还没开始"时误判 → 观察到过 busy
  (observed_busy)后回落才算完成。
- 兜底:2 秒内从未观测到 busy(极快 turn 在轮询间隙完成)时以"出现新 assistant 消息"为
  完成信号;持续无新消息 60 秒 → Timeout(不销毁子会话,可稍后 `wait_subagent` 收)。
- 父会话被用户停止(Esc / 停止按钮)→ 正在等待的和已在后台的子会话都停,连同它们启动的后台命令
  (`stop_work(Subagent)`,见 [background-tasks.md](background-tasks.md)「停止与叫醒」),但**不销毁**——已产出
  的工作保留,可在面板 / `/tasks` 里查看。
- **ChildFailed**:子会话回合以 provider 终止错误 / 上下文压缩失败 / 连续空回复耗尽 /
  max_iterations / hook 拦截结束(`AgentLoop::last_turn_failed()`,原因取
  `last_turn_error()`)→ `success=false`,文案 `[subagent X] failed before finishing: <error>`,
  最后一段输出标为 partial work。曾经这里一律报 completed,父会话把子会话临终前的一句
  "Now let me read..." 当成果,直到查产物才发现是空的。

## 3. 后端实现地图

| 文件 | 职责 |
|---|---|
| `src/host/session_host/tools/spawn_subagent_tool.{hpp,cpp}` | 两个工具本体 + `SubagentToolDeps{registry, client, config, fallback_permissions, on_spawn}`。daemon 里 deps 用 shared_ptr 延迟回填(ToolExecutor 先于 SessionRegistry 构造,见 worker.cpp) |
| `src/domain/session/session_storage.{hpp,cpp}` | `SessionMeta.parent_session_id`(空省略序列化);`purge_session_files(project_dir, id)` 删 jsonl + meta + `<id>/` 目录;`session_tree_purge.{hpp,cpp}` 的 `session_tree_delete_order` / `purge_session_tree` 给出「子会话在前、主会话最后」的删除顺序(Web 永久删除、TUI 设置中心、线程工具 `delete_thread` 共用) |
| `src/domain/session/session_manager.{hpp,cpp}` | `set_parent_session_id` / `current_parent_session_id`;start_session 重置、ensure_created/update_meta 落盘、resume_session 读回 |
| `src/host/session_host/session_registry.{hpp,cpp}` | `SessionEntry::{subagent_depth, parent_session_id}`;make_entry_locked 从 opts 写入 / 从 resumed_meta 恢复(恢复时强制 depth≥1);list_active 透出 parent 字段 |
| `src/domain/session/session_client.hpp` | `SessionOptions::{subagent_depth, parent_session_id}`、`SessionInfo::parent_session_id` |
| `src/apps/web/server_helpers.cpp` | `sessions_for_workspace(..., parent_filter)`:空 = 常规列表**排除**全部子会话;非空 = 只返回该父会话的子任务(active 部分跳过 workspace 过滤);`session_info_to_json` / `session_meta_to_json` 输出 `parent_session_id` |
| `src/apps/web/routes/routes_sessions.cpp` | `GET /api/sessions?parent=<id>`;`DELETE /api/sessions/:id?purge=1`(只收已归档主会话,连同子会话级联删除;子会话 / 未归档主会话 409;实现在 `server_helpers.cpp::purge_session_data`,与工作区路由同语义) |
| `src/apps/web/routes/routes_workspaces.cpp` | workspace 路由的 `?parent=` 同语义 |
| `src/apps/daemon/worker.cpp` | daemon 注册点(registry/client 就绪后回填 deps) |

### HTTP / 协议增量(详见 docs/daemon-api.md)

- `GET /api/sessions` 与 `GET /api/workspaces/:hash/sessions` 默认排除子会话;
  `?parent=<session_id>` 反查该父会话的子任务(后台任务面板数据源)。
- `SessionSummary` 增 `parent_session_id` 字段(普通会话为空串)。
- **子会话始终跟随主会话(用户决策,事后分析要完整上下文)**:哪里都没有单独归档 / 删除子会话的入口。
  归档路由对子会话回 `409 subagent sessions follow their main session and cannot be archived separately`
  (取消归档仍允许,用来清掉旧版本留下的标记);`?purge=1` 对子会话回
  `409 subagent sessions are deleted together with their main session`;`?parent=` 列出全部子会话,
  不看 `archived` 标记;「已归档会话」列表只列主会话。
- 永久删除(`DELETE …?purge=1`,两条路由同语义)只收已归档主会话,连同它的全部子会话(含还没落盘、
  只在内存里的)一起删,子会话在前、主会话最后,中途失败时主会话仍在可重试;任一子会话运行中 →
  `409 subagent session <id> is busy; abort it first`;未归档主会话 →
  `409 session must be archived before permanent deletion`。
- `tool_end` payload 的 `metadata` 原样透传(含 `subagent_session_id`),这是前端即时发现
  新子任务的通道之一。

## 4. Web「后台任务」面板

### 数据流

```
GET /api/sessions?parent=<主会话id>          ← 任务快照(标题/tokens/时间戳/busy)
父会话 tool_end(spawn_subagent/wait_subagent) → refetch
session_status 帧(未知 busy 会话)            → refetch   ← wait=true 期间父 turn 无
                                                            tool_end,靠它感知新子任务
子会话 WS 事件(busy/usage/session_updated)→ 任务行增量
```

- `web/src/lib/subagentTasks.js` — 纯状态层(Node 单测):快照归一化、refetch 合并
  (保留本地 aborted 标记)、事件增量、分组/徽标计数、列表行文案(`34.0k tokens`、运行中的耗时、
  结束后的「N 分钟前」)。子会话的工具事件不改任务列表(列表不显示工具统计,不为它重画整个对话)。
- `web/src/lib/useSubagentTasks.js` — hook:REST + WS 增量 + **对运行中任务
  `connection.retainSession`(不依赖面板开关)** —— 这是子会话的 permission_request /
  question_request 能到达 App 全局监听并冒泡的前提。parent 切换有迟到响应守卫。
- `web/src/components/SubagentPanel.jsx` 的 `BackgroundTasksView` — 详情栏「后台任务」页签的内容
  (每个会话一个页签,`previewTabs.js` 的 `openBackgroundTasksTab`,正在看的任务记在页签的 `taskId`,
  切页签回来仍停在原处):运行中 / 已完成两组。子代理是单行无边框的行:头像、标题、token 数,
  时间靠右(运行中是已跑多久,结束后是多久之前结束);只有运行中的多一行状态(运行中 / 正在停止…),
  别的都不显示,中止按钮悬停才出现;后台命令保持原来的卡片。已完成组没有归档 / 清除入口
  (子会话始终留在面板里);点子代理那一行原地切到只读
  transcript,历史请求带父会话的 `workspaceHash` —— Desktop 的 daemon 同时服务多个工作区,子会话
  不在内存里(Desktop 重启后、网状 agent 被换出)时只能按它读盘,否则 404 SESSION_NOT_FOUND(复用主会话
  Message/ToolBlock 紧凑渲染,`useSessionTranscript` live:'auto' 实时跟尾,AskUserQuestion
  工具行过滤不显示)。
- 入口:会话三点菜单「后台任务」、对话里的智能体分组卡片、摘要面板的运行中任务行与「N 已完成」。
- **头像**:每个子代理前面一个头像(`PixelAvatar.jsx` 的 `SubagentAvatar`):绑定了专家用专家的
  头像,否则按子会话 id 生成(`officeCharacters.js` 的 `subagentAvatarIdentity`;默认画成花瓣,
  可在设置里换成像素小人,见下面两条),所以同一个子代理在
  三处是同一张脸——后台任务页签的行、摘要面板的运行中任务行、对话里的「调用了 N 个智能体」
  (行首排开这几个子代理的头像,最多 6 张;外面包着的工具汇总行同样,「已处理」和进行中的行不画;
  展开后的每个智能体行也带)。后台命令没有头像,保持终端图标。四处都是 16px。
  工具汇总行里只有子代理时(`transcriptProjection.js::soleSubagentGroupOfActivity`),展开它直接列出
  智能体行(`SubagentAgentRows`),不再嵌一行同样写着「调用了 N 个智能体」的分组卡片;还有别的工具时
  (「读取 1 个文件，调用了 2 个智能体」)里面仍是可展开的分组行。
- **像素小人和专家头像上的状态图标**:右上角按任务状态画一个小图标,画法照桌面像素办公室(同一份像素模板,
  `assets/desktop_pet/office_characters.js` 的 `miniSprite`):运行中是三个点轮流跳,小人每 1.4 秒
  左右点一下头;已完成是一颗星,后台任务页签的已完成行只显示普通头像;已中止是红色感叹号;
  任务列表里查不到这个子代理时不画
  (`subagentTasks.js` 的 `subagentAvatarStatus`)。「画什么、画在哪、何时点头」在
  `avatarStatus.js`:所有运行中的头像共用一只 280ms 一拍的钟(三个点全场同步),有人订阅才开定时器、
  最后一个退订就停;点头的位移取整到设备像素(头像是最近邻放大的像素画,挪半个设备像素脸会抖)。
  等待授权 / 等待回答目前没有单独的图标(办公室里有),任务对象里没有这两种状态。
- **头像风格**(设置 > 外观 > 子代理头像,`SubagentAvatarStyleCards.jsx`;设置里没有单独的「子代理」一栏):
  花瓣(默认,配置值 `geometric`)或像素小人(`pixel`),只影响没绑定专家的子代理。
  存在 `config.json` 的 `web_ui.subagent_avatar_style`,走外观偏好那条路
  (`appearancePreferences.js` → `PUT /api/config/ui-preferences`,桌面版首帧注入)——桌面版每次启动
  端口都变,浏览器本地存储留不住,不能只存本地。App 把当前值放进 `SubagentAvatarStyleProvider`,
  `SubagentAvatar` 从那里读。
- **花瓣**(`geometricAvatar.js` + `GeometricAvatar.jsx`):一片花瓣绕中心转一圈拼成一朵,
  每朵一个颜色、深浅两档,画成矢量图。五个参数都由身份字符串的哈希决定:花瓣形状 5 种 × 瓣数
  (3 / 4 / 5 / 6 / 8)× 颜色 8 个 × 有无花心 × 是否转半格,共 800 种;同一个子代理到哪都是同一朵,
  但不保证一个会话里不撞(十个子代理里大约有一对颜色和形状都相同)。16px 下靠得住的区分只有颜色和
  轮廓,所以不画描边和渐变;颜色表里没有红色(留给出错)和灰色(留给已中止)。状态不叠像素角标:
  运行中整朵慢慢转(6 秒一圈,不跟随系统「减少动态效果」),结束后停住,被中止变灰。

### 权限 / 提问冒泡

- App.jsx 的全局 connection 监听本来就把**任何被订阅会话**的 `permission_request` 弹成全局
  PermissionModal(payload 带 session_id,`sendDecision` 自动路由)——所以权限冒泡的成本
  只是保证子会话被订阅(useSubagentTasks 做了)+ 来源标签。
- question 的可见性筛选(App 的 `visibleQuestionReq` 与 ChatView 的 `questionForView`)
  放宽为「activeId 或 activeId 的子任务」;ChatView 经 `onSubagentTasksChange` 上报
  子任务 id→标题映射给 App。
- PermissionModal / QuestionPicker 增可选 `originLabel`(「来自后台任务:〈标题〉」)。
- 子任务的问题挂起时用户直接在主会话输入框打字 = 插话:ChatView 把文本 POST 到
  **子会话**的 `/api/sessions/<child>/questions/interject`(payload 自带 session_id),
  子会话的 AskUserQuestion 以「用户改为直接输入」收掉、文本作为子会话同回合的 user
  消息紧跟工具结果提交,子代理据此继续;主会话 transcript 不会出现这条文本(它是
  给子代理的回复)。问题已结束(409 NO_PENDING_QUESTION)则退回主会话普通发送 / 排队。

## 5. TUI 支持

### SubagentHost(src/apps/tui/subagent_host.{hpp,cpp},进 acecode_testable)

SessionRegistry / LocalSessionClient 无 web 依赖 → TUI 进程直接实例化。host 职责:

- `on_spawned`(工具 `on_spawn` 回调):登记运行中任务 + `client_.subscribe` 订阅子会话
  事件。**订阅竞态兜底**:on_spawn 在 send_input 之后调用,极快 turn 可能在订阅前发完
  BusyChanged(false),订阅后补查一次「已空闲且已有 assistant 答复」即移除。
- 事件桥接(回调在子会话 loop 线程):`BusyChanged(false)` → 移除任务(右侧列**只显示
  运行中**,用户决策);`SessionUpdated` → 标题更新;`PermissionRequest` →
  `Deps::on_permission_request` 冒泡。快照经 `Deps::publish_tasks` 交付
  (main.cpp 写入 `TuiState.subagent_tasks` + PostEvent)。
- `/tasks` 后端:`list_tasks`(运行中 registry + 磁盘 parent 匹配的全部已结束,不看归档标记)、
  `abort_task`、`respond_permission`。
- 不显式退订:dispatcher 生命周期 = SessionEntry;host 析构(main 栈)→ registry 析构
  → 逐个 abort+join 子会话。

### TUI 主会话不在 registry 里的两个后果

1. 权限模式继承走 `SubagentToolDeps::fallback_permissions`(main.cpp 注入进程级
   PermissionManager)。
2. 深度限制天然成立:主会话按 depth 0 处理;子会话在 registry 里,再 spawn 被拒。

### Overlay 占用协议(并发确认的串行化)

子代理并发后,confirm/ask overlay 有三类占用者:主会话工具确认(`on_tool_confirm`)、
子会话的 AskUserQuestion(见下)、远程权限泵。协议:

- 占用条件 `!confirm_pending && !ask_pending`;等待在 `TuiState::overlay_cv` 上
  (100ms 超时轮询,各自的 abort 信号可打断)。
- 释放点(confirm submit / close_ask_overlay / shutdown 清理)`overlay_cv.notify_all()`。
- 远程权限泵不阻塞(UI 线程):子会话的 permission_request 入
  `TuiState::remote_confirm_queue`(host 回调 + PostEvent),CatchEvent 入口处在 overlay
  空闲时弹队占用 confirm overlay,`confirm_remote_session_id/request_id` 标记远程;
  submit 分支据此改走 `SubagentHost::respond_permission`(Allow→allow /
  AlwaysAllow→allow_session / Deny→deny),不 notify confirm_cv。
- confirm overlay 渲染 `confirm_origin_label`(`[subagent] 〈标题〉`)。

### AskUserQuestion 不需要桥接

TUI 与子会话**共享 ToolExecutor**,子会话执行的本来就是 TUI 版 ask 工具(直连
TuiState overlay,工具线程 wait ask_cv 天然带回结果)。只需两点:入口在 overlay_cv 上
排队等空闲;从 `ctx.session_manager->current_parent_session_id()` 判定子会话来源,设置
`ask_origin_label`(prompt 行显示)。daemon 路径不受影响(worker 注册的是
`create_ask_user_question_tool_async`,走 AskUserQuestionPrompter 事件)。

### 右侧栏与 /tasks

- `render_regular_sidebar` 的「Background Tasks」区块:bash 前台任务(原有)+ 子代理
  运行中任务(`●` + 标题截断 + 耗时);anim_thread 在 `subagent_tasks` 非空时持续
  tick(否则 `wait=false` 点火后主会话 idle,耗时不刷新)。
- `/tasks [list|abort <id>]`(builtin_commands.cpp,`CommandContext::subagent_host`
  仅斜杠 dispatch 路径注入):abort 支持 id 前缀唯一匹配;没有 clear(子会话不能单独清除)。
  TUI 退出时的 `cleanup_old_sessions` 只按主会话计 `max_sessions` 名额,被清理的主会话连同子会话
  一起删;父会话已不在的孤儿子会话按主会话计,否则永远清不掉。设置中心永久删除已归档主会话走
  `purge_session_tree`,同样连同子会话(并清搜索索引)。

## 6. 测试地图

| 文件 | 覆盖 |
|---|---|
| `tests/session_host/spawn_subagent_tool_test.cpp` | deps 缺失 / 空 prompt / fire-and-forget / 深度拒绝 / wait 全链路 / parent 持久化(ChildRecordsParentSessionId)/ resume 恢复身份(ResumeRestoresSubagentIdentityFromMeta)/ wait_subagent / worktree 与写边界继承(ChildSharesParentWorktreeWithWriteBoundary)/ LOOP 策略继承 / ChildFailed / 主 checkout 监视(WaitReportsMainCheckoutChangesMadeWhileChildRan)|
| `tests/agent/agent_loop_tool_lifecycle_events_test.cpp` | Yolo worktree 会话写边界(文件工具 / 继承 write_root / shell 写守卫) |
| `tests/worktree/worktree_tool_test.cpp` + `worktree_meta_roundtrip_test.cpp` | 继承 worktree 拒绝 Enter/Exit;meta `inherited` 往返与省略 |
| `tests/loop/loop_scheduler_test.cpp` + `loop_store_test.cpp` | `detect_workspace_touched` 真实 git;`workspace_touched` 持久化与 v3 迁移 |
| `tests/project_instructions/instructions_loader_test.cpp` | linked worktree 根止步(主 checkout 的 AGENTS.md 不再重复加载) |
| `tests/session/session_storage_test.cpp` | meta parent_session_id 回环 + 空省略 |
| `tests/web/web_server_smoke_test.cpp` | 列表隐藏 + ?parent= 反查;子会话不能单独 purge / 归档(PurgeRejectsSubagentAndUnarchivedMainSession)+ 普通 DELETE 不删盘;?parent= 不看归档标记、主会话永久删除级联子会话(PurgingArchivedMainSessionCascadesToItsSubagents) |
| `tests/tui/subagent_host_test.cpp` | 快照发布/BusyChanged 移除;list 合并运行中与全部已结束;abort 路由 |
| `tests/session/session_cleanup_test.cpp` | 退出清理只按主会话计名额、级联删子会话、孤儿子会话按主会话计 |
| `tests/session/session_tree_purge_test.cpp` | 删除顺序(子在前、主会话最后、不碰别的树)、连同子会话删数据与搜索索引 |
| `tests/session_host/thread_tools_test.cpp` | `delete_thread` / `set_thread_archived` 拒绝子会话(含子会话删自己),删主会话级联 |
| `web/src/lib/subagentPanelSplitArchitecture.test.js` | 子会话 transcript 带父会话工作区;面板没有归档 / 清除 / 删除入口 |
| `web/src/lib/subagentTasks.test.js` | 归一化/合并/事件增量/aborted 保持/分组/格式化(13 例) |

统一模式:EchoStreamProvider stub 让子会话 turn 真实完成(消息落盘、busy 迁移),不打真实 LLM。

## 7. 已知限制与 future work

- **no_workspace 父会话**:子会话继承父 cwd 但按普通 workspace 会话建档;`?parent=` 的
  磁盘扫描按请求 workspace 的 project_dir,所以 no_workspace 父的子任务 active 时可见、
  daemon 重启后扫不到(v1 接受)。
- **远程权限请求无取消回收**(TUI):子会话被 abort 后已入队/已展示的请求悬空,用户回应
  是 no-op(unknown request_id),无害但 overlay 需手动关。
- **purge 不清理 attention 记录**(session_read_state):量小,残留无 UI 影响。
- **写边界不是进程沙箱**:文件工具与 bash 里可证明的写目标被拦,`cd 主仓 && node fix.js`
  这类动态写入只能靠主 checkout 监视事后发现;并发子代理共享主 checkout 时监视结果无法
  归属到具体子会话。进程级沙箱落地后 bash 守卫可退役,文件工具那道边界要留(它们在
  daemon 进程内执行,沙箱管不到)。
- **TUI 右侧无已结束痕迹**(用户决策"只显示运行中");已结束任务经 `/tasks` 或 Web 面板查看。
- Future:父会话工具行的子代理流式进度(tool_update 通道,跨端受益);
  `.acecode/agents/*.md` 自定义 agent 类型(专属 system prompt / 工具白名单);
  Web 面板运行中 transcript 的输入接管。

## 8. 典型用法:多阶段流水线

每个阶段一个 SKILL.md(职责 + 读上一阶段交接 md + 写本阶段交接 md),出口写
「完成后调用 `spawn_subagent(prompt="/next-stage-skill <args>", wait=false)` 点火下一阶段」。
用户只需在第一个会话输入 `/stage-1 <需求>`,阶段间上下文零互通、信息只走交接文档,
每阶段在后台任务面板 / `/tasks` 独立可查。

## 9. 蜂群模式（网状）:agent_* 协作树(add-mesh-swarm-mode)

复刻 Codex Multi-Agent V2(`codex-rs/core/src/tools/handlers/multi_agents_v2/`、`agent/control.rs`、
`session/input_queue.rs`),语义逐条对齐,只有两处有意偏离:**工具名加 `agent_` 前缀**、
**agent 间信封用 user 角色**(Codex 用 assistant;连续两条 assistant 在 Anthropic / DeepSeek 一类
provider 上会被拒或合并)。

### 模式

- 会话级三态 `off | star | mesh`,存 `SessionMeta.swarm_mode`(off 省略)。入口:消息体
  `swarm_mode`(`"star"|"mesh"|"off"`,旧布尔 `true` = star)、`/swarm [star|mesh|off]`(TUI 命令 +
  daemon 内置命令共用 `session_host/swarm_command`)、headless `--swarm`。AgentLoop 每回合从
  SessionManager 读模式,切换只影响下一回合。
- 两套工具互斥(`swarm_mode_hidden_tools` → `ToolCapabilityPolicy::hidden_builtin_tools`,schema 与执行
  同一谓词):off / star 隐藏 6 个 `agent_*`;mesh 隐藏 `spawn_subagent` / `wait_subagent` 与全部
  thread 工具,调用被拒时文案指向替代工具。
- 网状树里还有运行中 / 待投递后续任务的 agent 时拒绝退出网状(`SessionRegistry::set_swarm_mode`
  守卫,Web 409);网状子 agent 自己不能改模式;Web 不接受直接发给网状子 agent 的输入(409,对应
  Codex「direct input is not allowed for multi-agent v2 sub-agents」)。

### 身份与持久化

- 子 agent 的 `parent_session_id` 恒为**根**会话 id(扁平挂在根下,后台任务面板 / 权限冒泡 / purge
  全部复用星型通道);真实层级是 `SessionMeta.agent_path`(`/root/a/b`,`session/agent_path` 移植
  Codex `AgentPath`,错误文案逐字一致)。根会话路径为空 = `/root`。
- 树目录 `path → session id` 落在根会话数据目录 `<project_dir>/<root_id>/mesh_agents.json`
  (`session/mesh_tree_index`),daemon 重启后按它重建,不扫全部 meta。

### 服务与投递

- `host/session_host/mesh/MeshAgentService`:每个根一棵 `Tree`(path → Record:session id、驻留、
  started / last_outcome / final_text / error_text、未加载时暂存的邮件 `held_mail`)。worker / TUI
  (`SubagentHost`,TUI 主会话是外部根)/ headless 各持一份,工具只捕获 `weak_ptr`。
- 邮箱在 AgentLoop(`engine/agent/mailbox/AgentMailbox`,对应 Codex `mailbox_pending_mails`):
  `deliver_inter_agent_message(envelope, trigger_turn)` 一律入箱;每次模型请求前(含回合第一次)由
  `TurnRunner::drain_inputs` 先 steering 后邮箱整体并入;回合以最终回答收尾时只排队的邮件留到下一
  回合;`trigger_turn` 邮件在空闲时由 `mailbox_wake` 任务唤醒(第一封作回合输入,其余随之并入)。
- 信封正文是 Codex InterAgentMessage 文本外包 `<inter_agent_message>`,metadata `inter_agent`
  `{type, sender, recipient, sender_session_id?, status?}`。NEW_TASK 计为真实用户消息(上下文锚点),
  MESSAGE / FINAL_ANSWER 是内部上下文;都不计可见回合、不进摘要、不触发 UserPromptSubmit。TUI / Web
  都把它显示成系统提示行(`inter_agent_display_text` / `web/src/lib/interAgentMessage.js`)。
- 完成回报(Codex `notify_parent_of_terminal_turn`):子 agent 回合 `Done` → 父 agent 邮箱收到
  FINAL_ANSWER(`trigger_turn=false`,**不唤醒**空闲的父);completed = 该回合最终回答,errored =
  `Agent errored: …` + 下一步提示,**interrupted 不回报**。父未加载时暂存,恢复后投递;根不在时丢弃并记日志。

### 六个工具(`tools/mesh_agent_tools.cpp`,串行执行,输出对齐 Codex)

| 工具 | Codex | 要点 |
|---|---|---|
| `agent_spawn` | `spawn_agent` | `task_name` + `message`(必填),`fork_turns`(`none`/`all`/正整数,默认 all,只继承用户消息与最终回答),`agent_type`(团队专家成员),`model` / `reasoning_effort`(`swarm.mesh.expose_model_overrides`,默认继承父);输出 `{"task_name": 路径}`;`fork_context` 报错;未知字段报错 |
| `agent_list` | `list_agents` | 只列已加载的 agent(根在前),状态 `pending_init` / `running` / `interrupted` / `{"completed":…}` / `{"errored":…}`,`path_prefix` 按段过滤 |
| `agent_send_message` | `send_message` | 入箱不唤醒,可发给根;成功输出空串 |
| `agent_followup_task` | `followup_task` | 唤醒空闲目标,运行中在消息边界投递;不能发给根 |
| `agent_wait` | `wait_agent` | 等本 agent 的邮箱活动或插话;默认 30s,低于 10s 夹取并注明,超过 1h 报错;输出 `{"message","timed_out"}` |
| `agent_interrupt` | `interrupt_agent` | 返回中断前状态;不能打断根或自己;未加载目标视为 not_found |

### 驻留(Codex V2Residency)

- `swarm.mesh.max_concurrent_agents` 默认 4 **含根**,即每棵树最多驻留 3 个子 agent。满了换出
  最久没有活动、已有结果、无待办与空邮箱的子 agent(`registry.destroy`,记录仍在磁盘);一个都换不出
  时报 `collab spawn failed: agent thread limit reached`(投递恢复时是 `collab tool failed: …`)。
- 给未加载的 agent 发消息 / 后续任务会先 `registry.resume` 恢复(可能换出别的),再投递并冲刷暂存邮件。
- `on_agent_loaded` 回调让 Web(`track_subagent`)与 TUI(`SubagentHost::on_spawned`)对新建 / 恢复的
  子会话重新订阅事件。

### 前端与 TUI

- Web 输入框:「蜂群模式（星型）」「蜂群模式（网状）」两个互斥菜单项;芯片 = 服务端模式(messages
  快照 / `session_updated{swarm_mode}`)+ 未提交的本地选择,只有不同才随消息提交(`web/src/lib/swarmMode.js`)。
- 后台任务页签复用星型的任务行,`agent_path` 放在行的悬停提示里;页签只由用户打开,派子代理不自动弹出。
- TUI:`/swarm`;侧栏运行中任务以路径为显示名。

### 有意未复刻 / 与 Codex 的差异

- Codex 首次请求不 drain 邮箱(邮件要等下一次采样),这里回合第一次请求就并入。
- Codex 父 agent 未加载时丢弃完成回报;这里非根父 agent 暂存到恢复时投递。
- 未做:采样中途因新邮件抢占流式输出、环境上下文里的 `<subagents>` 名册、`agent_interrupt`
  后的 `<turn_aborted>` 标记、消息板 / 模型目录(Codex 也默认关闭)、共享预算与邮箱上限(Codex 无)。

### 测试地图

| 文件 | 覆盖 |
|---|---|
| `tests/session/agent_path_test.cpp`、`mesh_swarm_domain_test.cpp`、`inter_agent_message_test.cpp` | 路径 / 模式名 / 工具互斥 / 信封 / fork_turns / 树索引 |
| `tests/agent/agent_mailbox_test.cpp`、`agent_loop_mesh_mailbox_test.cpp` | 邮箱等待;运行中并入、空闲触发唤醒、只排队、agent_wait 结局 |
| `tests/session_host/mesh_agent_service_test.cpp` | spawn → 回报、send / followup、参数校验、LRU 换出与恢复、上限、interrupt、errored、嵌套、退出守卫、重启重建、工具输出契约 |
| `tests/session_host/swarm_command_test.cpp`、`tests/config/config_swarm_test.cpp`、`tests/headless/headless_options_test.cpp` | `/swarm` 文本、配置夹取、`--swarm` |
| `web/src/lib/swarmMode.test.js`、`interAgentMessage.test.js`、`subagentTasks.test.js`、`chatInputQueue.test.js` | 芯片状态、信封显示、面板路径、排队模式 |
