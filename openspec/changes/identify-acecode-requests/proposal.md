## Why

ACEModel 无法可靠地从通用 HTTP 库的 User-Agent 识别 ACECode。

## What Changes

- 发往 ACEModel 的模型请求默认附带 X-ACE-Client，值为 ACECode。
- 保留显式设置、第三方请求和现有会话亲和逻辑。

## Capabilities

### New Capabilities

- `acemodel-client-marker` — 第一方模型请求的客户端标识。

### Modified Capabilities

无。

## Impact

模型提供商、模型列表探测及图片请求。后台只用于请求统计。
