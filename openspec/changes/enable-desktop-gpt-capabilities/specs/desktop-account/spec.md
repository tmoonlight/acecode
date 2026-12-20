## Purpose

桌面集成登录按当前账号提供临时的对话模型目录。用户可以直接向 GPT 模型发送图片，在输入框选择本次会话的思考深度，同时保留独立设置的自定义模型。

## ADDED Requirements

### Requirement: Managed GPT chat capabilities

Desktop SHALL enable image input and session reasoning depth for managed GPT chat models. Valid effort declarations take priority over local defaults. This policy MUST remain scoped to the signed-in chat catalog.

#### Scenario: Missing capabilities
- **WHEN** a managed GPT chat model reports missing or false vision and no usable reasoning declaration
- **THEN** the user can send images and choose low, medium, high or xhigh, plus max for GPT 5.6 and later
- **AND** the session uses the upstream default effort until the user selects a depth

#### Scenario: Session override and reset
- **WHEN** a user selects a depth and submits a picture
- **THEN** the Responses request contains the picture and selected effort
- **AND** resetting to default clears only that session's override

#### Scenario: Server supplies a menu
- **WHEN** the catalog supplies a valid list and optional default effort
- **THEN** the picker and request validation use precisely those values

#### Scenario: Separate configuration
- **WHEN** the user selects a manually configured GPT model, a different model family or an image generation tool
- **THEN** the managed GPT chat defaults do not apply
