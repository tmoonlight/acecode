## Why

到点的定时任务在同一工作区已有定时任务运行（或本任务上一次还没结束）时被记为错过，定时任务页显示「工作空间在该时间已有定时任务运行，已错过且不会补跑」；保存或启用时，同一工作区两个任务排在同一分钟还会被 409 拒绝。用户要求去掉这层限制，让多个定时任务同时运行。

## What Changes

- `claim_due` 不再检查同一任务或同一工作区的活动运行，到点一律开始运行，不再产生 `missed/workspace_busy`
- 创建、修改、重新启用不再做同工作区同分钟冲突检查，去掉 `409 SCHEDULE_CONFLICT` 与响应里的 `conflict` 字段（REST 与 `create_scheduled_task` / `update_scheduled_task` 工具同口径）
- 定时任务页去掉冲突提示；旧版本写下的 `workspace_busy` 历史记录仍按原文案显示
- 取代 `allow-concurrent-manual-loop-runs` 中「手动运行与自动计划重叠时，自动调度记为错过」的场景

## Capabilities

### New Capabilities

- `scheduled-task-concurrent-runs`：到点运行可与任何活动运行重叠，同一工作区可安排同一时间

### Modified Capabilities

- `scheduled-task-manual-run`：手动运行与自动计划重叠时，自动运行照常开始

## Impact

- C++：`loop_store.cpp`（`claim_due`、`create_loop`、`update_loop`）、`loop_schedule.cpp`（删除 `find_schedule_conflict`）、`loop_scheduler.cpp`、`routes_loops.cpp`、`scheduled_task_tool.cpp`
- Web：`LoopPage.jsx` 去掉 409 冲突文案
- 文档：`docs/daemon-api.md`、帮助文档定时任务一篇、内置技能 `scheduled-task` 与 `acecode-desktop-usage`（种子版本号随之升级）
