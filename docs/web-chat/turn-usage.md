# 回复末尾的用量与模型

每一轮回复做完后，末尾栏（复制、分叉那一行）里显示「62.40K Tokens」和这一轮用的模型，排在时间前面。做法仿 WorkBuddy：它在同一位置放「共消耗 + 积分 + 模型名」，ACECode 没有积分，直接显示 token。

## 显示什么

- **数字**只算没有命中缓存的 token：这一轮每一步模型请求的 `total_tokens - cache_read_tokens` 之和，也就是未命中的输入（含写入缓存的部分）加输出，不是最后一次请求的上下文大小。减法在前端做（`turnUsage.js`），落盘的记录和 `done` 事件里的 `total_tokens` 仍是全部用量，所以这个数字比 设置 > 使用情况 里的小。模型服务不报缓存命中时，整段输入都算未命中。各语言都用 K / M / G、固定两位小数，不足一千显示原数（`usageStats.js::formatTurnTokens`）；设置页的统计仍按界面语言用万 / 亿或 K / M。
- **模型**用保存的模型名，与输入框里的模型选择器一致；没有保存名时用模型 id。一轮里换过模型就按使用顺序用 ` + ` 连起来。
- 有任何一步的模型服务没有报用量，那一步按本地估算计入，文字变成「约 …」。
- 全部用量是 0，或会话记录来自没有这项数据的旧版本，就什么都不画。
- 不包含：子代理自己的用量（在子代理的会话里）、标题 / 摘要压缩 / 预测消息 / 侧边对话 / 自动模式裁决等辅助请求。

## 「一轮」怎么算

从一条用户提问到下一条提问之前都是同一轮。下面两种情况的输出接在同一轮后面，用量也并进去，只在这一轮最后一个末尾栏显示一次：

- 被叫醒的回合：后台任务跑完、目标续跑、其它智能体来信。只算第一个回合的话，目标续跑几十轮后数字仍停在第一轮。
- 回合中途的插话（`metadata.turn_steer`）和工具代发的提示词（`metadata.synthetic_user_prompt`）：它们是 user 角色，但不是新的提问。

## 数据从哪来

| 位置 | 职责 |
|---|---|
| `src/domain/session/turn_usage.hpp` | 记录格式 `turn_usage`，以及单独那条记录的生成与识别 |
| `src/engine/agent/model_step/turn_usage_accountant.cpp` | 每一步用量入账时记下这一步实际用的模型 |
| `src/engine/agent/turn/turn_finalizer.cpp` | 回合收尾时落盘，并把同一份内容放进 `done` 事件 |
| `web/src/lib/turnUsage.js` | 纯函数：收集、按页合并、按轮合计、决定画在哪一行 |
| `web/src/components/TurnUsage.jsx` | 末尾栏里的文字 |

- 用户发起的回合：挂在已有的 `turn_timing` 记录上，键是 `metadata.turn_usage`，分叉、回退时跟着那条走。
- 被叫醒的回合：单独落一条 `[Turn usage]`（`role: system`、`transcript_only`）。**不要**改成给它们写 `turn_timing`：那条记录的存在就表示「用户的回合结束了」，预测消息和会话状态都据此判断。
- 实时靠 `done` 事件，不等补拉：停止和出错的回合不会补拉计时记录。`busy_changed(false)` 先到，对话状态会把同一回合随后的 `done` 当成重复的收尾丢掉，所以用量在那道过滤之前取。
- 按 `turn_id` 加 `completed_at_ms` 去重：断线重连会重放 `done`，重试同一条提问时回合编号又相同。
- 只加载到一轮的后半段、提问还在更早的一页时：有第一个回合的记录就照常显示，没有就先不显示不完整的数字，翻出那一页后补上。
- 分享出去的会话不带这项数据（分享方按白名单转发，不含 system 记录和 `done` 的用量）。

## 改后要跑

`web/src/lib/turnUsage.test.js`（随 `pnpm test`）、`tests/agent/turn/turn_usage_record_test.cpp`，以及 `web/scripts/test-turn-usage.mjs`（真 daemon、假模型服务和真浏览器，不在 `pnpm test` 里）。
