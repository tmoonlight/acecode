# Design

## Context

ACEProxy 桌面目录的 vision 字段来自布尔值，未声明图片输入时也会传 false。部分 GPT 缺少 reasoning。现有输入框、会话校验和 Responses 请求都依赖账号同步生成的 ModelProfile。

## Goals / Non-Goals

让图片路由和深度选择共用同一份临时模型信息。保留现有凭据、发布范围、模型标识和生图绑定。普通模型探测仍遵循 add-composer-reasoning-depth 的显式声明规则。

## Decisions

- 在构建 DesktopCatalog 时集中补齐能力。仅改前端会导致会话校验失败，在通用探测中猜测能力会影响手填密钥的模型。
- 以账号目录中的 gpt- 前缀识别对话型号，忽略大小写，排除 gpt-image。仅在现有解析器未取得有效档位时补齐 low、medium、high、xhigh。跟随 ACEProxy 的 max 规则为 GPT 5.6 起的版本和 Daybreak 别名提供最大档。缺省时不主动传 effort，避免改变用户未调整时的推理成本。
- 保留服务端显式档位和默认值。由既有会话覆盖机制校验、切换、重置并向 Responses 传递选择。

## Risks / Trade-offs

- 新型号的可用档位可能不同。有效目录声明优先，保留受限菜单回归测试。
- 服务端无法区分未声明视觉和显式禁用。按集成登录的产品规则仅对 GPT 对话型号覆盖 false。

## Migration Plan

更新客户端后首次账号同步即重建目录。回退客户端即可恢复旧行为，无需改写模型配置。
