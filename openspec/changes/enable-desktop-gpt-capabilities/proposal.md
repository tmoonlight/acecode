# Proposal

## Why

桌面集成登录后，ACEProxy 的部分 GPT 对话模型缺少视觉或思考档位声明。ACECode 会把图片降级成文字提示，输入框也无法切换思考深度。

## What Changes

- 为账号目录内的 GPT 对话模型默认开启图片输入。
- 保留有效的服务端档位和默认值。缺少可用档位时提供可切换的常用档位，未选择时沿用上游默认值。
- 手填密钥的模型、其他系列和生图工具维持现有行为。

## Capabilities

### New Capabilities

- `desktop-account` 在集成登录的临时模型目录中提供 GPT 对话能力，沿用同名在途规范。

### Modified Capabilities

无。

## Impact

影响账号目录构建、会话模型列表与请求参数。沿用既有输入框和会话覆盖机制，无配置迁移或新增接口。
