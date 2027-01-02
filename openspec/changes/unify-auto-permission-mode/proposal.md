## Why

试验版和原有自动模式共用放行规则，用户却要手动选两个模式。用户希望按会话实际沙盒状态启用 AI 自动确认。

## What Changes

- 将自动模式合并为 `auto`，旧名 `auto-review` 作为输入别名。保留裁决模型设置和既有审计。
- 沙盒可用时先应用原规则，再对允许代批的待确认调用进行 AI 裁决。未启用、禁用或不可用时沿用旧自动模式。
  （后半条已由 review-auto-mode-without-sandbox 取代：没有沙盒时同样裁决。）
- 本变更取代 add-auto-review-mode 中独立模式、无沙盒时裁决及各入口展示的规定。

## Capabilities

### New Capabilities

- `sandbox-auto-approval` 统一模式的有效条件、审批顺序和兼容性。

## Impact

权限、沙盒、AgentLoop、会话、各宿主入口、Web 设置、CLI、文档和测试。配置及接口路径保持兼容。
