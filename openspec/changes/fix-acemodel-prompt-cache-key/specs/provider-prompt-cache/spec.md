# Spec Delta

## Purpose

让支持提示词缓存标识的模型接口识别同一会话的连续请求，保留主会话和子会话各自的缓存身份，并在兼容网关拒绝扩展参数时维持正常调用能力，避免稳定提示词因缺少会话身份而重复计算。

## ADDED Requirements

### Requirement: ACEModel 请求携带会话缓存标识
系统 SHALL 对内置 ACEModel HTTPS 地址的 Responses 和 Chat Completions 请求发送当前会话的 `prompt_cache_key`，支持普通请求、流式请求以及完整 URL 配置。

#### Scenario: 同一会话连续请求
- **WHEN** 同一会话连续调用 ACEModel，包括工具结果返回后的请求
- **THEN** 请求携带相同且非空的缓存标识

#### Scenario: 子会话隔离
- **WHEN** 主会话与子会话交错使用同一个 provider
- **THEN** 每次调用携带所属会话的缓存标识，互不覆盖

### Requirement: 桌面登录模型的会话缓存
系统 SHALL 在桌面模型目录指定的准确 Responses 地址上，向流式和非流式请求传递已有的非空会话缓存键。

#### Scenario: 桌面登录模型连续执行工具
- **WHEN** 桌面主会话在工具调用前后请求模型，期间子会话也使用同一 provider
- **THEN** 主会话两次请求使用相同的键，子会话使用独立的键，缺少会话键的调用省略该字段

#### Scenario: 其他桌面站点路径
- **WHEN** 配置的地址仅与桌面端点域名相似，或使用不同路径、协议或端口
- **THEN** 不启用缓存键策略，也不发送桌面账号凭据

### Requirement: 两个服务地址使用同一缓存策略
系统 SHALL 把 ACEModel 目录地址与桌面账号地址视为同一服务，对两者的 Responses 和 Chat Completions 请求发送会话缓存键，并容忍主机大小写、默认端口、结尾斜杠与查询参数的写法差异。账号令牌的适用范围 SHALL 保持为准确的账号 Responses 地址。

#### Scenario: 手动配置账号地址
- **WHEN** 用户以自己的密钥配置账号地址并选择 Chat Completions 或 Responses
- **THEN** 请求携带会话缓存键

#### Scenario: 写法不同的账号地址
- **WHEN** 带有账号令牌来源的请求指向写法不同的账号地址或目录地址
- **THEN** 不发送账号令牌，请求以未登录结束

### Requirement: 会话标识同时通过请求头传递
系统 SHALL 在发往 ACEModel 服务且带有会话缓存键的请求上附加 `X-Session-Id` 请求头，值与缓存键一致；缓存键含不可见字符或过长时使用其摘要。用户已配置同名请求头时不得覆盖。系统不得为此发送 `Idempotency-Key`。

#### Scenario: 普通密钥通道的 Chat Completions
- **WHEN** 同一会话通过 Chat Completions 连续请求 ACEModel 服务
- **THEN** 每次请求携带相同的会话请求头，服务端据此保持上游缓存身份

#### Scenario: 显式会话亲和头
- **WHEN** 用户设置非空 X-Session-Affinity
- **THEN** 不注入优先级更高的 X-Session-Id

#### Scenario: 其他服务
- **WHEN** 请求发往 ACEModel 服务以外的地址，或调用没有会话缓存键
- **THEN** 不附加该请求头

### Requirement: 已验证端点边界
系统 SHALL 仅向已验证支持缓存键的端点启用该扩展；不得因模型名称、相似域名或包含 ACEModel 地址的路径而向其他地址启用扩展。

#### Scenario: 非标准端点
- **WHEN** 使用 HTTP、其他域名、非默认端口或不匹配的 API 路径
- **THEN** ACEModel 缓存扩展不启用，其他已有供应商策略保持原状

### Requirement: 显式拒绝后的兼容回退
系统 SHALL 在服务端明确拒绝 `prompt_cache_key` 时删除该字段后重试，并只对当前端点和模型记忆该回退；其他错误不得触发缓存参数降级。

#### Scenario: 当前模型不接受参数
- **WHEN** 端点明确返回缓存键不受支持
- **THEN** 后续请求对该端点和模型省略缓存键，切换模型或端点后独立判断
