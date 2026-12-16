# 设置 > 迁移:从 Claude Code / Codex / OpenCode 搬到 ACECode

设置 > 个人 > 迁移 有三张来源卡片。点「迁移」打开分步向导:选择 → 确认 → 迁移 → 完成。
后端在 `src/adapters/migration/`,接口在 `src/apps/web/routes/routes_migration.cpp`,
页面在 `web/src/components/MigrationSettings.jsx`(纯逻辑 `web/src/lib/settingsMigration.js`)。
接口格式见 [daemon-api.md](daemon-api.md) 的「Settings migration」一节。

## 规则

- **只读来源**:来源工具的文件一律不改,SQLite 以只读方式打开。
- **只补不覆盖**:同名的模型 / MCP / 命令 / 技能已存在就标「已存在」跳过;全局指令带来源标记,迁过一次不再追加。
- **登录状态不迁**:Claude 订阅登录(`.credentials.json`)、Codex 的 ChatGPT 登录(`auth.json`)都不搬。拿别家的令牌来用会把原软件的登录顶掉。
- **接口密钥默认不勾**:模型条目带密钥,用户自己勾选才迁;页面和接口响应里只出现「含密钥」标记,不出现密钥本身。MCP 只显示命令名或地址,参数、环境变量、请求头不显示。
- **ACECode 已经直接在读的不复制**:OpenCode 兼容开关(`skills.reuse_opencode`)打开时,`~/.claude/skills`、`~/.agents/skills`、OpenCode 的技能与命令目录、`~/.codex/hooks.json` 只显示「已生效」。
- **不往用户仓库里写文件**:项目里的 CLAUDE.md / AGENTS.md ACECode 本来就读,不做转换。
- **只给本机请求**:扫描会读用户主目录、迁移会搬密钥。先验身份再看来源地址,分享访客得到与其它接口一致的 401。

## 迁什么、迁到哪

| 类别 | Claude Code | Codex | OpenCode | ACECode 里的位置 |
|---|---|---|---|---|
| 模型 | `settings.json`(叠 `settings.local.json`)的 `env`:`ANTHROPIC_BASE_URL` + `ANTHROPIC_AUTH_TOKEN` / `ANTHROPIC_API_KEY`,模型取 `ANTHROPIC_MODEL`、`model`(别名不算)、`ANTHROPIC_DEFAULT_*_MODEL`,都没有时用 `claude-sonnet-5-5`;地址补 `/v1` | `config.toml` 的 `model_providers.<id>`(`base_url`、`experimental_bearer_token` 或 `env_key` 指向的环境变量、`wire_api = responses` → Responses 协议),模型取顶层与 `profiles` 里指向它的 `model` | `opencode.json` 的 `provider`(`options.baseURL` / `apiKey`,`{env:X}` 会展开)+ `auth.json`,每个 `models` 一条,顶层 `model` 也算;`@ai-sdk/anthropic` 走 Anthropic 协议 | 已保存的模型(走「新增模型」同一条写入路径) |
| MCP | `~/.claude.json` 的 `mcpServers`、桌面版 `claude_desktop_config.json`(含 MSIX 包目录) | `[mcp_servers.x]`,`url` 型带 `http_headers` 与 `bearer_token_env_var`,`enabled = false` 的不列 | `mcp`:`local` 的命令数组拆成命令 + 参数,`remote` 是地址 | 全局 MCP(config.json),远程地址拆成主机 + 路径 |
| 全局指令 | `~/.claude/CLAUDE.md` | `~/.codex/AGENTS.override.md`(有就用它)或 `AGENTS.md` | `~/.config/opencode/AGENTS.md` | 追加进 `~/.acecode/AGENTS.md`(已有 CLAUDE.md 而没有 AGENTS.md 时追加进 CLAUDE.md),每段前一行 `<!-- imported-from: 来源 路径 -->` |
| 技能 | 已生效 | `~/.codex/skills/<名>` 复制(`.system` 等点开头的不复制);`~/.agents/skills` 已生效 | 已生效 | `<数据目录>/skills/<名>` |
| 命令 | `~/.claude/commands/**/*.md`,写入时补 `arguments: claude` | `~/.codex/prompts/*.md` | 已生效 | `<数据目录>/commands/<名>.md`(ACECode 自己的命令目录:只读 markdown 命令,不受兼容开关影响,同名时 OpenCode 与项目里的命令优先) |
| 钩子 | 不迁 | `~/.codex/hooks.json` 已生效 | 不迁 | — |
| 会话 | `~/.claude/projects/*/<id>.jsonl` | `state_*.sqlite` 的 `threads` 列表 + 每个线程的 rollout 文件,rollout 已被压缩时读 `thread_history_*.sqlite` | `opencode.db`,1.x 与 2.x 两种表结构都认 | 会话所在文件夹对应的项目,没登记的文件夹自动登记 |

命令文件里的 `arguments: claude` 让 ACECode 按 Claude Code 的参数规则展开(`$ARGUMENTS[0]` / `$0` 从 0 开始,
没有占位符时末尾追加参数);`argument-hint` 会带到命令提示里。

## 会话

- **默认勾选**:最近 30 天、每个项目最多 50 条;其余在「显示全部会话」里。文件夹已经不在的会话不能迁(没有项目可放)。
- **转换**:保留真实的工具调用与结果行(不像 Codex 那样压成文字),思考 / 推理内容丢掉(换了模型就失效),图片换成「[图片]」占位。
  每条消息的 `metadata.imported_from` 记来源与原会话 id;没有结果的工具调用补一条占位结果,找不到调用的结果丢掉(否则发给模型会报错)。
  时间、标题、归档状态沿用原会话(OpenCode 也一样;侧栏「从 OpenCode 导入」仍用导入时间,靠 `keep_source_times` 区分)。
- **Claude Code**:沿 `parentUuid` 从最后一条主线消息往回走(回退 / 重试留下的分叉不要),压缩处经 `logicalParentUuid` 接回压缩前的历史;
  侧链(子代理)、元消息、压缩摘要、接口报错消息不迁;斜杠命令还原成「/命令 参数」,本地命令输出不迁,`<system-reminder>` 去掉。
  列表只读文件开头一段(工作目录、第一条输入)和末尾一段(标题),一个会话文件可能有几百 MB。
- **Codex**:列表取编号最大的 `state_N.sqlite` 的 `threads`;`source` 是 JSON 的(子代理、审核线程)不列;
  Codex 自己从 Claude 导入的线程(`external_agent_session_imports.json`、`claude-cowork-import-history.json`)不列,
  免得同一会话出现两份。正文优先读 rollout 的 `response_item`;Codex 注入到 user 角色的上下文(`# AGENTS.md instructions`、
  `<environment_context>` 这类整段标签)不算用户输入。新版 Codex 会把几天前的 rollout 压成 `.jsonl.zst`(本机 30 天内的
  214 个线程有 131 个已压缩),这时读编号最大的 `thread_history_N.sqlite` 里该线程的 `thread_items`(界面用的投影:
  userMessage / agentMessage / commandExecution / fileChange / mcpToolCall …,用户输入里没有注入内容),命令、改文件、
  MCP 调用分别还原成 `shell` / `apply_patch` / `mcp__服务器__工具` 的调用与结果;库有几 GB,只按线程走索引读,扫描时
  取一次有条目的线程 id。rollout 与条目都没有的线程才标「记录文件不存在」。没有状态库的旧版逐个读 rollout 第一行。
- **OpenCode**:沿用侧栏「从 OpenCode 导入」的转换与按项目存放的导入记录,两个入口互认;子代理会话不列。
  2.x 首次启动会把 1.x 的表搬进 `session_v2` 等新表并保留旧行,所以有新表就只读新表。
- **扫描容错**:配置与会话分开兜底,单个会话文件或配置项读不了只记日志、跳过这一项,不让整个来源列不出来。
- **去重**:Claude Code / Codex 的记录在 `<数据目录>/migrations/session-imports.json`;记录在、且 ACECode 那边的会话文件还在,才算迁过。
  迁过之后原会话又有了新内容,不会跟着更新(没做)。

## 已知没做的

- 项目级配置(`.mcp.json`、项目 `.claude/commands`、Claude 本地范围的 MCP)、钩子转换、子代理 → 专家、记忆、Codex 执行规则、
  Codex 项目 → ACECode 项目、Claude 桌面版 Cowork 会话、ChatGPT 网页导出、自动同步。

## 测试

- `tests/migration/migration_test.cpp`:TOML 子集解析、两家会话转换、Codex rollout 被压缩时改读 thread_items、工具配对修复、
  三个来源的扫描、文件类迁移的幂等、会话导入与去重、默认勾选范围、OpenCode 2.x 表与沿用原时间。
- `tests/skills/opencode_command_test.cpp`:ACECode 自己的命令目录只读 markdown、`arguments: claude`。
- `web/src/lib/settingsMigration.test.js`:分组、勾选、确认摘要、进度、结果分组。
