# 后台任务(后台命令 / 后台子代理)

让模型放心把长任务交出去:命令或子代理在后台跑,结束时框架自动把结果送回会话;
会话在跑就在下一个模型边界插入,空闲就开一个新回合(有人停掉的任务、会话被用户停止之后到的
通知例外,只写进记录,见「停止与叫醒」)。做法参照 Claude Code 与
opencode(两者源码已核对),要点是「框架兑现叫醒」,而不是靠模型轮询。

## 组成

| 位置 | 职责 |
|---|---|
| `src/adapters/tool/shell_process.{hpp,cpp}` | 一条 shell 子进程的启动(沙箱令牌 / bwrap / Seatbelt)、非阻塞读、退出检查、杀进程树。从 bash 工具拆出,好让跑到一半的命令整体交给后台 |
| `src/adapters/tool/background_tasks.{hpp,cpp}` | 会话级登记表:一个泵线程轮询本会话全部后台任务,输出写 `<scratch>/background/<id>.log`;结束 / 新输出(monitor)/ 长时间无输出时生成通知;关闭时杀掉还在跑的命令 |
| `src/engine/agent/background/agent_background.cpp` | AgentLoop 持有登记表;通知经邮箱(与网状蜂群信封同一个)投递,`trigger_turn` 唤醒空闲会话;状态变化发 `background_task` 事件与 TUI 回调;`request_background()` 递增「转后台」信号 |
| `src/adapters/tool/bash_tool.cpp` | `run_in_background` / `monitor` 参数;前台超时**转后台而不是杀掉**;收到「转后台」信号时把进程连同已读输出交给登记表;开头是长 sleep(≥25 秒)的命令直接拒绝 |
| `src/adapters/tool/background_notice.{hpp,cpp}` | 通知写进历史那一刻补上的内容:晚了多久送到、会话在任务运行期间被停过、没有为它开回合 |
| `src/adapters/tool/stop_background_task_tool.cpp` | 模型停止后台任务,等它结束并直接返回最终状态(最多 5 秒);不带 id 时列出运行中的 |
| `src/host/session_host/session_registry_stop.cpp` | 「用户停止」的统一入口 `SessionRegistry::stop_by_user` |
| `src/host/session_host/tools/spawn_subagent_tool.cpp` | `wait=false` 交给父会话登记表观察,结束时通知父会话;`wait=true` / `wait_subagent` 收到「转后台」信号时停止阻塞;子会话自己的后台任务没完不算做完 |
| `src/apps/web/routes/routes_background_tasks.cpp` | 列表、输出末尾、停止、转后台四个接口(见 docs/daemon-api.md「Background tasks」) |

## 停止与叫醒

用户反馈过两件事:停掉主任务后,后台任务一结束主代理又自己动起来;手动停掉后台任务,主代理立刻
开一个新回合。现在的规则(用户 2026-12-10 拍板):

| 发生了什么 | 会话空闲 | 会话在跑 |
|---|---|---|
| 后台任务自然结束、到运行上限、monitor 有新输出 | 叫醒,开新回合 | 下一个模型边界插入 |
| 后台命令很久没有输出(静默提醒) | 丢弃(子代理、headless 叫醒) | 下一个模型边界插入 |
| 用户停掉某个后台任务 | 只写进记录 | 下一个模型边界插入 |
| 模型用 `stop_background_task` 停 | — | 工具结果里直接给最终状态,不另发通知 |
| 用户停止主会话 | 后台子代理一起停,后台命令继续跑;到下一个回合开始之前,所有后台通知只写进记录 | 同左 |

- **停止主会话走 `AgentLoop::stop_work(MainSession)`**,不是 `abort()`。`abort()` 只结束回合,修复会话、
  关闭流程、「立即发送」(`interrupt_turn`)用它,不连带停子代理、也不影响叫醒。入口:网页停止按钮
  (WS `abort`)、消息通道 `/stop`、后台任务面板停子代理都经 `LocalSessionClient::abort` →
  `stop_by_user`;TUI 主会话不在 registry 里,经 `SubagentHost::stop_main_work`。
- **被停的子代理连同它启动的后台命令一起停**(`stop_work(Subagent)`)。不停的话父会话一直等不到它
  结束(`child_busy` 把它的后台命令算进去),命令一结束又会把子代理叫醒接着干。
- **网状蜂群也一样**:停根会话停掉整棵树,排着的后续任务不再自动开工(`MeshAgentService::stop_descendants`),
  根会话留一条记录写明哪些 agent 被一起停了。这里与 Codex 不同(它让子 agent 继续跑);模型用
  `agent_interrupt` 打断子 agent 的行为不变。
- **「不叫醒」由邮箱按住,不看 abort 标志**:`AgentMailbox::hold()` 在同一把锁里把已经排着的邮件降为
  不触发、并让之后到的后台通知也不触发,下一个回合开始时 `release()`。只看 abort 标志不行:排队的
  唤醒任务会照跑,回合开头又会把标志清掉。
- **只记录的通知马上落盘**(工作线程上的 `record_silent_notices`),不留在邮箱里:这样它排在用户下一条
  消息之前,会话卸载也不丢。元数据有 `recorded: true`,判断「对话停在哪条消息」(重试最后一条用户消息,
  服务端 `is_transcript_bookkeeping`、网页 `trailingUserMessageRetry.js`)时跳过它。
- **通知写清时间和原因**:开始与结束的本地时刻(模型没有时钟)、谁停的(`stop_reason`);送到时再补晚了
  多久、用户几点停过工作并提醒不要接着做。补充说明写进历史后不再改动,提示词缓存前缀不变。

## 几条约定

- **通知是内部上下文,不是用户发言**:落盘为 user 角色 + `metadata.background_task`。
  `llm/message_predicates.hpp` 的 `is_background_task_message` 与网状蜂群的非 NEW_TASK
  信封同等对待:不计回合、不当标题 / 摘要、不触发 UserPromptSubmit、不建检查点、
  不进分叉历史;Web 转成系统提示行但**不画进对话**(用户反馈「后台命令已完成」那行纯属
  干扰,结果在摘要面板和详情栏的后台任务页签里看),TUI 显示成系统行。Web 折叠回合时,
  前一回合已收尾(task_complete 或助手正文)的通知仍负责开始新回合,前一回合保留自己的
  总结;回合中途插入的通知不切分回合(`transcriptProjection.js` 的 `turnHasEnded`);切分后
  `projectCollapsedTranscriptItems` 把通知行滤掉,刚被唤醒、还没内容的回合只留实时活动行。
- **转后台的三个时机**:前台命令超时;用户插话(`steer_input` 递增信号,让消息能
  马上送到模型);用户手动(Web 活动行「转到后台」、TUI Ctrl+B、`POST /background`)。
  Esc 中断回合仍然杀前台命令,不影响已在后台的命令;后台子代理一起停(见「停止与叫醒」)。
- **完成判定**:登记表在通知交给 Sink 之前仍把任务算作活跃(`running_count`),
  headless 与子代理完成判定据此不会在「任务结束」与「通知进邮箱、开回合」之间
  的空隙里误判为空闲。
- **Web 呈现**:详情栏「后台任务」页签(每会话一个,后台命令与子代理合在一个列表:后台命令是
  卡片,子代理是带头像的单行无边框行,见 [subagents.md](subagents.md) 第 4 节)。摘要面板的
  「后台任务」分组常驻,列运行中的任务和耗时,末尾一行「N 已完成」,点它打开页签。子代理列表里
  `created_at` 为空时(子会话刚建好还没写元数据)按第一次看到的时间计时
  (`subagentTasks.js` 的 `mergeSubagentTaskList`)。
- **对话里的状态挂在工具行上**(对齐 Claude 桌面版,其工具行按工具调用 id 查后台任务状态):
  发起任务的工具行照常折在「已处理」里。任务还在跑时,包着它的每一层折叠条(已处理 / 工具分组 /
  「调用了 N 个智能体」)文字带炫光,最里面那条工具行同样带炫光并给出「查看实时输出」(打开后台
  任务页签并定位);任务结束各层一起停,失败或被停止时只有工具行按出错显示。折叠条**只加炫光、
  不转圈、文案不变**——转圈只表示回合在跑。会话空闲时对话末尾**不画**「N 个后台任务正在运行」:
  那一行转圈曾让用户以为回合没结束、不敢发下一条,别加回去。关联键是工具结果的
  `metadata.background_task_id`,且必须同时带 `background_origin`(`stop_background_task` 的结果
  也带任务 id,但它不是启动者);判定都在 `backgroundTasks.js`(`startedBackgroundTaskId` /
  `itemHasRunningBackgroundTask` / `indexBackgroundTasks`)。查不到任务(旧会话、daemon 重启过)按
  普通已完成行显示。
- **静默提醒**:后台命令持续无输出 20 分钟提醒一次模型,之后间隔翻倍。**只插进正在跑的回合,
  不叫醒空闲的主会话**,也不写进记录。2026-12-20 用户反馈半夜自动消耗 token:一条 17:33 起没有
  输出的命令在 18:33、19:53、22:33、次日 03:53 各叫醒会话一次,每次带着 13 万 token 的上下文。
  子代理与 headless 例外,仍会叫醒:它们要等后台命令结束才算做完,不提醒的话一条卡住的命令会让
  等结果的一方永远等下去。代价是主会话里卡住的命令要等用户下次说话、或在后台任务面板里才会发现。
- **生命周期**:后台任务属于会话的 AgentLoop;会话销毁、daemon 退出、TUI 退出时
  杀掉还在跑的命令。daemon 重启后不恢复。
- **headless**:回合结束后若还有后台任务、待投递的通知或被唤醒的回合,等全部结束
  (连续两次确认空闲)再输出最后一条回复并退出。

## 测试

- C++:`tests/tool/background_tasks_test.cpp`(登记表、bash 后台化、长 sleep 拦截、停止来源);
  `tests/agent/agent_loop_background_stop_test.cpp`(什么时候叫醒、什么时候只记录、重试);
  `tests/session_host/user_stop_test.cpp`(停主会话连带停子代理、单独停子代理);
  `tests/session_host/mesh_agent_service_test.cpp` 的 `UserStopOfTheRootStopsTheWholeTree`。
- 真实 daemon:`tests/scripts/background_stop_acceptance_test.py`(假模型服务,重放上面两个现场)。
- Web:`web/src/lib/backgroundTasks.test.js`(命令任务状态、通知消息呈现、转后台按钮判定、
  工具行认领任务与折叠条炫光判定);`conversationLivenessArchitecture.test.js` 守着「末尾不画
  后台进度行、折叠条不转圈」。
