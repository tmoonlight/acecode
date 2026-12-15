# Tasks

## 5. 兼容性复核（2026-12-16）

- [x] 5.1 统一默认 HTTPS 端口的识别，保持用户配置的会话亲和头优先，补回归并验证。

## 1. 缓存策略修复

- [x] 1.1 扩展已验证 ACEModel 两种接口的缓存键传递，完成端点、主/子会话、协议转换及兼容回退测试，并同步设计说明。

## 2. 集成验证

- [x] 2.1 Windows 增量构建并运行 provider 与前缀稳定性相关测试，执行 OpenSpec 严格校验和差异检查。
- [x] 2.2 构建可运行产物，完成真实 ACEModel 连续请求验证，记录缓存用量及运行实例加载状态。

## 3. 桌面登录模型补验（2026-12-15）

- [x] 3.1 用桌面目录地址复现缓存键丢失，覆盖 Responses 请求、会话隔离、拒绝回退与端点边界。
- [x] 3.2 复用桌面 Responses 精确地址判断，传递已有会话键，保持其他端点和凭据边界不变。
- [x] 3.3 构建 Windows Release 产物，执行相关回归、OpenSpec 严格校验与差异检查，记录验证范围。

## 4. 实测与补漏（2026-12-15）

- [x] 4.1 用 gpt-6-luna 在正式服务上测量登录账号与八种手动配置的缓存命中率，定位仍然偏低的接法。
- [x] 4.2 两个服务地址统一识别，ACEModel 请求附加 `X-Session-Id`，账号令牌范围保持精确地址。
- [x] 4.3 用包含修复的构建复测全部手动配置，补充回归测试并完成构建、全量测试与静态检查。

### 实测结果

每项为一个三轮会话，约 10 次请求，数值为首次请求之后的缓存命中率。修复前用修复之前的开发构建测得，行为与已发布的 1.0.53 相同。

| 接法 | 修复前 | 修复后 |
|---|---|---|
| 登录账号，账号内模型 | 9.7%（线上会话累计） | 99.6% |
| 账号地址，钱包密钥，Responses | 21.8% | 99.4% |
| 账号地址，钱包密钥，Chat Completions | 11.1% | 99.4% |
| 账号地址，普通密钥，Responses | 17.1% | 98.7% |
| 账号地址，普通密钥，Chat Completions | 44.7% | 99.4% |
| 目录地址，钱包密钥，Responses | 99.5% | 99.4% |
| 目录地址，钱包密钥，Chat Completions | 99.4% | 99.4% |
| 目录地址，普通密钥，Responses | 99.4% | 99.4% |
| 目录地址，普通密钥，Chat Completions | 36.9% | 99.4% |

- 普通密钥通道 Chat Completions 的直接对照：仅请求体带键时连续 4 次请求缓存读取为 0，附加 `X-Session-Id` 后第 2 次起全部命中。
- 登录账号一项在附加请求头之前测得，通过带修复构建的受管 daemon 与账号内的 gpt-6-luna 完成，钱包实际扣费 0.00509 美元。附加请求头后未再用登录账号复测，同一通道与地址改用钱包密钥复测为 99.4%。
- 并发：钱包通道的 Responses 与普通密钥通道的 Chat Completions 各同时运行 3 个会话，每个会话首次请求之后均为 99.4%。
- 全部测量的估算花费约 0.12 美元。未覆盖触发压缩的长会话、子代理与上游不是 OpenAI 系的模型。
- 正式服务的测量使用提交 18ab1b9df8 加本次改动的构建。推送后的提交在干净检出中重新构建并运行全量单测。

## 2026-12-15 验证记录

- 精确地址判断收成 `OpenAiResponsesProvider::is_account_endpoint`，缓存键、账号凭据范围与限流上限共用。回归测试在 `tests/provider/desktop_account_requests_test.cpp`。
- 复现：临时去掉账号地址的缓存键判断后重新构建，三条缓存键用例失败，请求体中没有 `prompt_cache_key`。恢复后通过。
- Windows x64 Ninja Release 构建目录 `build/proxy-auth-tests` 构建 `acecode` 与 `acecode_unit_tests` 成功。`DesktopAccountRequests.*:DesktopAccount.*:AceModelPromptCache.*:OpenAiPromptCache.*:OpenAiResponsesProviderTest.*:OpenAiResponsesTest.*:AgentLoopTermination.RequestPrefix*` 及模型绑定、工厂、重试策略、生图相关共 158 项，156 项通过，2 项依赖独立密钥的联网用例跳过。
- 分层、文件行数、所有权、映射、文档路径检查与 OpenSpec 严格校验通过。
- 全量单测分 8 片并行运行，7799 项通过。3 项在并行负载下失败（`SessionReasoningTest.BusyTurnAndQueuedChatBeforeBusyAcceptChanges`、`SessionRegistry.BusySessionTransitionsDrivePowerGuard`、`TrayUnreadIcon.ReleasesIconsAndHandlesInvalidInputs`），均与本次改动的文件无关，单独重跑通过；其中托盘图标一项单独运行时也偶发失败。
- 未做真实账号请求的命中率复测。使用真实凭据另起一个受管 daemon 会续期并作废运行中实例的访问令牌，因此没有执行。运行中的桌面版仍是旧构建，需要重启到包含修复的版本后，从会话用量核对缓存读取。
- 已发布的 1.0.53 不升级就不会携带缓存键，服务端未改。v1.0.54 已打标签但未完成发布，修复计划随 v1.0.55 发布。
- 对照配套后端的钱包通道代码：客户端传入的缓存键原样转发并用作上游会话头，缺失时不补任何标识。该通道选择上游账号时未见按会话固定账号的逻辑，是否影响命中率尚未确认。

## 2026-10-18 验证记录

- Windows Release 构建成功；`AceModelPromptCache.*:OpenAiPromptCache.*:OpenAiResponsesProviderTest.*:OpenAiResponsesTest.*:AgentLoopTermination.RequestPrefix*` 共 71 项测试通过。
- OpenSpec 严格校验及本次代码差异的 `git diff --check` 通过。
- 真实 Responses 验证会话 `cache_key_smoke_20261018_183726`：三次请求输入分别为 12,537 / 12,567 / 12,597 token，缓存读取为 0 / 12,416 / 12,416；后两次命中率为 98.80% / 98.56%。服务端账本核对一致。
- 2026-10-18 18:39（Asia/Taipei）确认 Desktop 会话空闲后正常退出并重启，当前 Desktop PID 54204、daemon PID 30508，健康检查成功，daemon 使用本次构建的 `build/Release/acecode.exe`。
- 修复产物 SHA-256：`aa1106339c24c0d41948a047f0aa7341b0ba34960eab15fc28aac4fcaf6f0627`。旧产物保留为 `build/Release/acecode.before-cache-key-20261018.exe`；其他原有 TUI/独立 Web 进程未重启。
- 原有四个 Responses 脏文件的 SHA-256 与实施前一致，未覆盖其中的用户修改；服务器配置未改变。
