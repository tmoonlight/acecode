# 实时 Transcript 状态所有权方案

Status: Approved for implementation

## 目的

规定 Web/Desktop 聊天中实时 transcript 状态的唯一所有者与唯一写入方式，
消除“渲染快照回写实时状态”造成的流式内容丢失。

## 现场结论

用户反馈长会话在高速出字时正文短暂“乱码”：已经显示出来的段落中间随机缺
汉字、标点和换行，而更靠后的文字已经出现；回合结束后内容又自动恢复正确。

对该会话的一次回复取证：

| 环节 | 结论 |
| --- | --- |
| 模型 / SSE | 正确 |
| `AgentLoop` 累计 | 正确，最终正文完整 |
| `EventDispatcher` / WebSocket | 244 个文本增量事件，序号连续无缺口 |
| 增量顺序拼接 | 与最终持久化的 355 字正文完全一致 |
| 连接状态 | 无断线、无重连、无乱序告警 |
| 浏览器状态合并 | **偶发丢片段** |

因此问题不在模型、服务端或传输，而在浏览器端的状态合并。

Markdown 不是根因，只是放大器：丢掉一个反引号、星号或换行，后面一整块的
结构和样式都会变形，看起来比实际丢失的几个 token 严重得多。

回合结束后恢复正常，是最终完整 `message` 与 self-heal 用权威快照覆盖了损坏
的流式草稿，属于兜底生效，不是问题消失。

## 失效路径

修复前，`useSessionTranscript` 里同一份实时状态有两个写入者：

1. `applyEvent` 在 WebSocket 事件到达时同步读写 `stateRef.current`；
2. 一个被动 `useEffect` 把某次渲染保存的旧 `state` 写回 `stateRef.current`。

React 18 的被动 effect 在提交后异步刷新，而 WebSocket 消息、REST 回调与定时
刷新都是独立的宏任务，两者的相对顺序由事件循环决定：

```text
提交 A+B                    -> 排入被动 effect 任务 P
WS token C 到达             -> 读 stateRef(A+B),写 stateRef(A+B+C)
P 执行(闭包里是 A+B)       -> stateRef 被写回 A+B          <- 丢失点
WS token D 到达             -> 读 stateRef(A+B),写 stateRef(A+B+D)
```

C 已被正确接收并推进了序号，所以这条路径在观测面上完全隐形：

- 传输层看不出乱序，序号去重不会拦截任何事件；
- `lastSeq` 依然单调增长，只是跳过了 C；
- 服务端 replay 数据完整；
- 只有页面正文随机缺少中间片段。

长会话渲染更慢，React 更容易让出主线程，提交与被动 effect 刷新之间的窗口
更宽，因此同样的代码只在大会话上稳定复现。

## 设计原则

1. 实时状态只有一个所有者，只有一个写入口。
2. 每次状态推进都必须基于最新已提交状态计算。
3. 渲染层只订阅状态，不得持有任何反向写入口。
4. “读取当前状态 → 计算 → 写回”必须在一次提交内原子完成。
5. 最终完整消息与 self-heal 保持为最后一道保险，而不是修复手段。

## 总体结构

```text
WebSocket 事件 / 历史加载 / 追赶重放 / 定时刷新 / UI 动作
                        |
                        v
        singleWriterStore.commit(producer)    <- 唯一写入口
                        |
                        v
              已提交状态(单一真相)
                        |
                        v
        useSyncExternalStore 订阅(只读)
                        |
                        v
     transcriptProjection -> transcriptWindow -> ChatView DOM
```

## 写入契约

`web/src/lib/singleWriterStore.js`

| 成员 | 契约 |
| --- | --- |
| `getState()` | 返回当前已提交状态；两次提交之间对象身份稳定 |
| `commit(producer)` | 唯一写入口；`producer` 必须是函数，入参恒为最新已提交状态 |
| `subscribe(listener)` | 通知不携带状态，订阅者必须重新 `getState()` |
| `getRevision()` | 状态版本号，单调递增，供诊断与测试断言 |

`commit` 只接受 producer 是刻意的：值形式的写入天然允许调用方传入一份过期
快照，而 producer 形式在入口就消灭了这种可能。

返回同一对象或空值表示“无变化”，不升版本、不通知订阅者，因此 reducer 对
重复/过期事件的幂等结果不会引发多余渲染。

订阅者在通知里再次提交（例如 self-heal 覆写）时，嵌套 producer 仍读到最新
状态；通知循环用重入标记保证既不丢通知，也不会递归重复广播同一份状态。

## React 边界

`useSessionTranscript` 用 `useRef` 持有 per-hook store 实例，渲染值来自：

```js
const state = useSyncExternalStore(subscribeStore, getStoreSnapshot, getStoreSnapshot);
```

`useSyncExternalStore` 是 React 18 面向外部可变数据源的官方入口，保证渲染读到
的快照与提交一致，并在快照于渲染中途变化时重新渲染。hook 内不再存在
`useState` 镜像，也不存在任何 `setState`，所以“渲染快照”与“实时状态”不可能
再分裂成两份真相。

代价是快照在渲染中途变化时会多一次重渲染。这是用可见的少量重渲染换取正确性；
长会话的 DOM 量已由尾部窗口限制，单次渲染成本可控。

### 行 key 在同一层里不能重复

重复 key 在正式版里没有任何报错，后果是：列表前面一有增删（补进更早的历史、回合结束换成
「已处理」），React 就把重复的旧行漏在页面上，既不复用也不删除。那一行和从它点开的浮层从此
不响应任何操作。用户看到的是图片查看层放大、关闭都没反应，悬停提示却还在。

- 服务端的消息 id 只有用户消息和错误消息是 uuid，其它是「角色 + 正文 + 时间」的哈希；工具结果
  没有时间戳，同一张图读两次就是同一个 id。**不要**单独拿 `messageId` 当行的 id，图像行
  （`transcriptProjection.js::mediaGroupId`）另外带上 tool call id。
- `TranscriptItems` 和 `AttachmentStrip` 渲染时再过一遍 `uniqueListKeys`，兜住其它来源的重复。

改这里之后跑 `web/scripts/test-image-preview-duplicates.mjs`（真浏览器，不在 `pnpm test` 里）。

## 单次原子提交

以下写路径全部收敛为单次 `commit(producer)`，读取与写回之间不再有时间差：

| 写路径 | 提交内容 |
| --- | --- |
| WebSocket 事件 | `reduceTranscriptEvent`，附带 effects 经闭包带出后再派发 |
| 会话切换重置 | 属于新会话的初始状态 |
| 历史加载 | 加载结果与实时尾巴的防回退合并 |
| 追赶重放 | `applyTranscriptReplayEvents` |
| 定时刷新 | 重新加载的历史 |
| 加载失败 | `loadState: 'error'` |
| 标题更新 | 新标题 |
| self-heal 覆写 | 权威历史加载、最近一轮比对与覆写 |

对外仍导出 `getState` 与 `updateState`，但 `updateState` 只接受 producer。
`ChatView` 的 self-heal 覆写把“读取当前状态、加载权威历史、比对最近一轮”整体
移入 producer，因此不再存在“读到的状态”与“写回的状态”之间的窗口。

## 交互契约

- 流式过程中任意时刻已呈现的 assistant 正文，必须是该回合最终正文的前缀。
- 序号不大于已应用序号的事件必须被忽略，且不改变流式正文。
- 历史加载与流式并发时，更完整的实时尾巴优先，界面不得被更旧的快照截断。
- 会话切换后，上一会话的内容不得残留。
- 窗口边界、tail-follow 与手动回看语义不变；本方案不新增任何 `scrollTop` 写入。

## 未覆盖范围

- 不新增流式分块协议字段（`turn_id` / `chunk_index` / `content_offset`）。现场
  证据显示服务端序列连续且完整，本次先消除客户端双写；协议级完整性校验作为
  后续独立变更评估。
- 不改变渲染节流策略，不引入 animation frame 合批，避免把正确性修复与性能
  调整混在一起。
- 不改 daemon 事件生成、`seq` 语义、replay ring、Markdown 渲染与投影折叠。

## 第二个消费者：聊天排队输入

`ChatView` 的排队输入状态（busy 期间提交、渲染成 `QueueCardList` 卡片堆）原本
是同一种双写结构：`updateQueueState` 命令式写 `queueStateRef.current`，另一个
被动 `useEffect` 又把渲染快照写回同一个引用。可见后果是排队消息被吞，或者已经
取消的卡片重新出现并被真的发出去。

它现在复用同一个 `createSingleWriterStore`：

| 写路径 | 提交内容 |
| --- | --- |
| 入队 / 取消 / 重试 / 编辑 | 对应的 `chatInputQueue` 纯函数 |
| `drainQueuedInput` | 取出队首与标记 `SENDING` 在同一次提交内完成 |
| 发送成功 / 失败 | 按 id 标记完成或失败 |
| 用户消息落库 | 整轮遍历与写回在同一次提交内完成 |

`chatInputQueue.js` 的状态机与 `QueueCardList` 的渲染行为不变，只是状态所有权
换成了 store。

## 思考过程(展示思考过程)

设置 > 常规 > 对话「展示思考过程」(`web_ui.show_thinking`,默认关)打开时,每个回合的
模型思考汇成一个可折叠区域,放在用户消息后面。只是显示:请求、落盘记录、发给模型的内容都不变。

- **思考挂在条目上**,不另建条目种类。历史里 assistant 消息的 `reasoning_content` 挂在这条
  消息产出的第一个条目上(正文为空的工具步骤就是第一个工具伪行,不能每个伪行各带一份)。
  实时的 `reasoning` 片段先暂存在 `pendingReasoning`,这一步出现第一个条目(回复草稿、工具行、
  新的 assistant 消息)时挂上去,之后同一步的片段续在那个条目上;`model_step_start`、回合收尾、
  整份重载时清空。
- **去重随条目走**:回放时草稿被已落盘的消息顶掉、`tool_start` 命中已落盘的工具,思考跟着
  丢弃;回放的工具调用伪行(daemon 的顺序是思考 → 伪行 → `tool_start`)命中历史、或命中已落盘
  工具时,暂存的那份直接清掉,否则工具还在跑时重连,新建的工具行会再挂一份。所以 WS 重连、
  回合中途打开会话都不会显示两份。
  `reasoning` 增量本身没有 id,**不要**改成直接按增量累加出新条目。
- **投影层汇总**:`projectCollapsedTranscriptItems` 在 `showThinking` 为真时,按回合原始条目的
  顺序收集 `reasoning`,产出一个 `reasoning_block`;最后一个回合再接上调用方传入的
  `pendingReasoning`。自愈对比、子代理、共享会话的投影不传这个选项,不受影响。
- **纯文本显示**(`ReasoningBlock.jsx`,`whitespace-pre-wrap`),不走 Markdown:思考里出现的
  visual / mermaid 代码块不能被执行。回合进行中默认展开并跟到最新一行,结束后默认收起。

单测:`web/src/lib/sessionTranscriptReasoning.test.js`(实时、重载、回合中途打开、同一步
并行工具中途打开、工具运行中 WS 重连、WS 重连六种路径,每段思考只出现一次)。

## 验证契约

| 门槛 | 内容 |
| --- | --- |
| 流式前缀不变量 | 高速重放整段回复，每次提交后正文都是最终正文的前缀，收尾一致 |
| 回归见证 | 按同一时序驱动旧的双写模型，证明它确实产出非前缀正文 |
| 写入口守护 | 值形式的回写被 `commit` 拒绝 |
| 幂等 | 重复与低序号事件不改变正文，也不升版本 |
| 并发 | 更旧的历史快照不截断实时尾巴 |
| 会话切换 | 重置后不残留上一会话内容 |
| 排队回归见证 | 按同一时序驱动旧的双写模型，证明它确实吞掉中间那条排队消息 |
| 排队原子性 | 取消后 drain 取不到该条；取件与标记 `SENDING` 同次提交；整轮完成标记不覆盖期间的新入队 |
| 架构守护 | hook 与 `ChatView` 都不出现渲染快照回写、本地 state 承载实时状态、值形式写入；自愈与 drain 在单次提交内读写 |

对应测试：`web/src/lib/singleWriterStore.test.js`、
`web/src/lib/transcriptStreamIntegrity.test.js`、
`web/src/lib/chatInputQueueIntegrity.test.js`、
`web/src/lib/singleWriterOwnershipArchitecture.test.js`。
