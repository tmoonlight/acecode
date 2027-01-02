# ACECode 使用手册

ACECode 是一个运行在终端里的 AI 编程助手，基于 FTXUI 提供交互式 TUI 界面，支持多轮对话和自动工具调用。

---

## 目录

1. [快速开始](#1-快速开始)
2. [启动参数](#2-启动参数)
3. [首次配置](#3-首次配置)
4. [界面说明](#4-界面说明)
5. [基本交互](#5-基本交互)
6. [键盘快捷键](#6-键盘快捷键)
7. [斜杠命令](#7-斜杠命令)
8. [Shell 直通模式](#8-shell-直通模式)
9. [工具调用与权限确认](#9-工具调用与权限确认)
10. [权限模式](#10-权限模式)
11. [会话管理](#11-会话管理)
12. [Skills（技能扩展）](#12-skills技能扩展)
13. [MCP 服务器](#13-mcp-服务器)
14. [配置文件详解](#14-配置文件详解)
15. [常见问题](#15-常见问题)
16. [Daemon 模式（HTTP / WebSocket 后台服务）](#16-daemon-模式http--websocket-后台服务)

---

## 1. 快速开始

```bash
# 直接启动，进入交互界面
./acecode

# 首次使用，先登录，账号里的模型直接可用
./acecode login

# 想用自己的模型，运行配置向导
./acecode configure
```

启动后，在底部输入框中输入你的问题或指令，按 `Enter` 发送即可。

---

## 2. 启动参数

| 参数 | 说明 |
|------|------|
| _(无参数)_ | 启动新会话 |
| `login` / `logout` | 登录、退出 ACECode 账号 |
| `configure` | 运行配置向导（交互式设置 provider、model、API key 等） |
| `-r` | 启动 TUI 后立即打开历史会话选择器 |
| `--resume` | 恢复最近一次会话 |
| `--resume <session-id>` | 恢复指定 ID 的历史会话 |
| `--yolo` | YOLO 模式：绕过所有权限确认，自动执行所有工具调用（等同 `-dangerous`） |

**示例：**

```bash
./acecode -r                         # 打开会话选择器，由用户选择历史会话
./acecode --resume                   # 恢复最近会话
./acecode --resume abc123            # 恢复 ID 为 abc123 的会话
./acecode --yolo                     # YOLO 模式启动，无需任何确认
```

---

## 3. 首次配置

最省事的是登录 ACECode 账号：运行 `./acecode login`，或在界面里输入 `/login`。在浏览器里打开显示的网址（换一台设备打开也可以），登录后把页面上的授权码粘贴回来。账号里的模型会出现在 `/model` 里，对话和生图使用账号余额。

想用自己的模型，运行 `./acecode configure` 启动配置向导，按提示选择：

1. **Provider（服务商）**
   - `copilot` — 使用 GitHub Copilot（需要有效的 Copilot 订阅）
   - `openai` — 使用兼容 OpenAI 接口的 API（本地模型、云端端点等）
   - `anthropic` — 使用 Anthropic Messages API（手动填写模型 id）

2. **模型名称**
   - Copilot：如 `gpt-4o`、`claude-3.5-sonnet` 等
   - OpenAI 兼容：填写你的 API 端点支持的模型名
   - Anthropic：填写 Anthropic 模型 id

3. **API 配置**（openai / anthropic provider 需要）
   - Base URL：API 地址，如 `http://localhost:1234/v1` 或 `https://api.anthropic.com/v1`。Anthropic 协议的请求地址是 Base URL 加 `/messages`，第三方兼容网关的地址也要写到 `/v1`（例如 `https://api.example.com/anthropic/v1`）
   - API Key：鉴权密钥

Desktop / Web 在「设置 > 模型」新增模型时，第三方 Anthropic 兼容网关可选左侧的 **Custom Anthropic-compatible API**，或在 **Custom OpenAI-compatible API** 的「API 协议」里选 **Anthropic Messages**，两者等价；切换协议时已填的模型 ID、Base URL 和 API Key 会保留。填好 Base URL 和 API Key 后可点「探测模型」，按 Anthropic 的 `GET /v1/models` 接口拉取模型列表；网关没有实现这个接口时会探测失败，模型 ID 仍可手动填写。

配置保存在 `~/.acecode/config.json`。配置向导会写入一条默认 `saved_models` 条目并设置 `default_model_name`，之后启动无需重复配置。

启动加载配置时，`saved_models` 数组顺序按旧到新解释。如果出现同名条目，ACECode 会保留最后一条（最新条目）的原名，把前面的同名条目依次重命名为 `原名-<6位小写十六进制hash>`，避开已有名称后原子写回 `config.json`，再继续启动。因此 `default_model_name` 仍会指向保留原名的最新条目。若重复名称自动修复无法写入，或修复后仍有保留前缀、必填字段等其他配置错误，启动仍会报告配置错误并退出。

如果非空的 `default_model_name` 已经不在非空的 `saved_models` 中，ACECode 不会中断启动，而是选用数组第一条模型，并尝试只把新的默认名称原子写回 `config.json`。写回成功或失败都只记录不含密钥、端点和请求头的日志；如果主日志此时尚未初始化，记录会静默写入 `~/.acecode/logs/config-<日期>.log`。即使写回失败，本次启动也会继续使用内存中的第一条模型，下次加载时再重试。刻意留空的默认名称不会触发这项修复，也不会出现额外提示、弹窗或通知。

每次 `config.json` 完整解析、自动修复并通过全部配置校验后，ACECode 都会把它保存为 `~/.acecode/config-backups/last-good/config.json`；通过应用写入的有效配置也会同步更新这份快照。如果之后手工修改的 JSON 存在语法、类型、范围或配置语义错误，ACECode 会把错误文件的原始字节单独存入 `~/.acecode/config-backups/invalid/`，原子恢复上一份有效 JSON，并只重试加载一次。恢复过程及备份路径会写入日志，但不会记录 JSON 内容、密钥、请求头或解析输入。

自动回滚后，下一次进入 Web 或 Desktop 时会出现一次“配置已自动回滚”警告窗口，并显示错误配置的备份目录；确认后不再显示。除此之外不会产生恢复 toast 或其他 UI 提示。TUI 和无界面启动会直接继续运行，待处理的警告保留到下一次进入 Web/Desktop。旧版本没有预先生成有效快照，或现有快照本身也无效时，ACECode 不会猜测或覆盖当前错误文件，而是保留原文件并按原有配置致命错误退出。备份可能包含密钥等敏感配置，请勿直接分享。

#### 选 provider / model 的键位

`configure` 里浏览 models.dev catalog 或选 Copilot 模型时，会进入一个 FTXUI 的交互选单：

- `↑` / `↓`：逐行移动高亮
- `PgUp` / `PgDn`：按页翻动（默认 30 行/页）
- `Home` / `End`：跳到第一条 / 最后一条
- 输入数字 `1-9`：直接跳到第 N 行（500ms 内连续输入可以支持两位数如 `42`）
- `/` 后跟关键字：按名称和元数据做大小写不敏感子串过滤；`Backspace` 编辑过滤词
- `Esc`：过滤模式下清空过滤词回到普通模式，普通模式下取消选择退出
- `Enter`：选中当前高亮行
- `c`：模型选单里等同于 `<Custom model id...>`（手动输入模型 id）

当 stdout 不是终端（管道 / 重定向）时，`configure` 自动回落到旧的纯文本数字选单，脚本化调用不受影响。

### GitHub Copilot 认证

首次使用 Copilot provider 时，acecode 会自动启动 Device Flow 认证：

1. 界面显示一个验证码（如 `ABCD-1234`）和验证网址
2. 在浏览器中打开该网址，输入验证码并授权
3. 认证成功后，token 会自动保存，后续启动无需重复操作

---

## 4. 界面说明

```
+--------------------------------------------------+
|  acecode v1.x.x  |  /path/to/your/project       |
+--------------------------------------------------+
|                                                  |
|  [user]   你好，帮我写一个 hello world            |
|                                                  |
|  [assistant] 好的，这是一个 Python 的...          |
|                                                  |
|  [tool]   file_write: hello.py                   |
|  [system] File written successfully              |
|                                                  |
+--------------------------------------------------+
|  [copilot] model: gpt-4o     tokens: 1.2k/128k  |
+--------------------------------------------------+
|  > 你的输入...                                    |
+--------------------------------------------------+
```

| 区域 | 说明 |
|------|------|
| **顶栏** | 显示版本号和当前工作目录 |
| **对话区** | 多轮对话内容，可滚动查看 |
| **底部状态栏** | 当前 provider、模型名称及 token 用量 |
| **输入框** | 输入你的消息，支持自动换行 |

**消息角色颜色：**
- `[user]` — 你发送的消息
- `[assistant]` — AI 的回复
- `[tool]` — 工具调用的执行详情
- `[system]` — acecode 系统提示（命令结果、错误信息等）

---

## 5. 基本交互

### 发送消息

在底部输入框中输入内容，按 `Enter` 发送。AI 会流式输出响应，你会看到文字逐渐出现。

### 等待和取消

- AI 思考或执行工具时，状态栏会显示"Thinking..."动画
- 按 `Escape` 可以中止当前正在进行的 AI 回复或工具执行

### 工具输出显示

当 AI 调用 `bash` / `file_read` / `file_write` / `file_edit` 等工具后，对话区默认只显示一行摘要，例如：

```
   -> → bash  npm install
   <- $ Ran · npm install · 2.3s · 1.4KB
```

或：

```
   -> → file_edit  src/apps/cli/main.cpp
   <- ✎ Edited · src/apps/cli/main.cpp · +5 · -2
```

摘要包含图标、动作（Ran / Read / Wrote / Created / Edited）、对象（命令或文件路径）和关键度量（耗时、字节、行数或 diff 增删）。成功时显示为绿色，失败时显示为红色并额外展开前 3 行错误输出方便诊断。

**展开完整输出**：用方向键把焦点移到某条工具结果上，按 `Ctrl+E` 可以切换这一条结果；按 `Ctrl+O` 可以全局展开或折叠工具输出。展开态保留 2000 个真实行的安全上限。

**图标风格**：默认使用 Unicode 图标（✍ / ✎ / →）。如终端对这些 glyph 渲染不佳，启动前设置环境变量 `ACECODE_ASCII_ICONS=1` 可切换为 ASCII 字母（W / E / R）。

**bash 大输出**：bash 命令总输出超过 100KB 时，acecode 采用"头 40% + 尾 60%"的截断策略，中间插入 `[... N bytes omitted ...]` 标记；这样既保留命令启动时的上下文（参数、路径），也保留最终的错误信息。

**会话持久化**：上述摘要字段只存在于界面渲染时，不写入 `.acecode/projects/<hash>/` 下的会话 JSONL；完整工具输出始终保留。历史会话、MCP 和其他没有摘要的工具会回退到按终端宽度折叠的 3 个可视行预览；即使返回值是内部包含字面量 `\n` 的超长单行 JSON，也不会默认铺满屏幕。

### 队列发送

如果 AI 还在处理上一条消息，你可以继续输入并发送，消息会进入队列，等 AI 空闲后自动发出。

---

## 6. 键盘快捷键

| 按键 | 功能 |
|------|------|
| `Enter` | 发送消息 / 确认选择 |
| `Escape` | 取消 AI 响应（等待时） / 退出 Shell 模式 / 拒绝工具确认 |
| `Ctrl+C` | 第一次清空当前输入并提示再次按下；1 秒内连续按两次退出程序 |
| `Page Up` | 对话区默认向上滚动 1 行；用 `/page-step off` 可改为按页滚动 |
| `Page Down` | 对话区默认向下滚动 1 行；用 `/page-step off` 可改为按页滚动 |
| `Home` | 滚动到对话区最顶部 |
| `End` | 滚动到对话区最底部（跟随最新消息） |
| `Up` / `Ctrl+P` | 输入历史回调（上一条） / 斜杠下拉菜单向上 |
| `Down` / `Ctrl+N` | 输入历史回调（下一条） / 斜杠下拉菜单向下 |

> **输入历史持久化**：`Up` / `Down` 回调的队列是**以工作目录为单位**持久化的（存于 `~/.acecode/projects/<hash>/input_history.jsonl`），默认保留最近 10 条。退出 acecode 后下次在同一目录启动，按 `Up` 依然能直接召回上次的命令，无需 `/resume`。用 `/history` 查看，用 `/history clear` 清空当前目录的历史；在 `config.json` 里把 `input_history.enabled` 置为 `false` 可关闭该功能。
| `Tab` | 补全斜杠命令（下拉菜单中选中后确认） |
| `Ctrl+P` | 在空闲状态下循环切换权限模式 |
| `Ctrl+E` | 聚焦到工具结果行时展开/折叠完整输出；其他情况下把光标移到输入末尾 |

### `@` 文件和文件夹引用

在 TUI 或 Desktop 输入框的光标位置输入 `@`，会列出当前会话工作目录的直接子文件夹和文件；继续输入 `@src/ma` 会逐层进入 `src` 并过滤名称。隐藏项也会显示，但不会递归扫描整个仓库。

- `Up` / `Down`：切换候选
- `Enter`：引用当前文件或文件夹
- `Right` / `Tab`：进入当前文件夹，继续选择其子项
- `Escape`：只关闭建议面板，不删除已经输入的文本

从 `@` 建议中选择的文件会写成 `@src/apps/cli/main.cpp`，文件夹引用会保留尾部分隔符（例如 `@docs/`）；路径含空格时自动写成 `@"设计 文档/"`。引用只是路径提示，ACECode 不会在选择时上传文件或递归读取文件夹，agent 会根据任务需要使用现有文件工具读取。

Desktop 的“添加上下文”菜单使用一个“文件或文件夹”入口。它打开同一个系统文件窗口：正常选择一个或多个本地文件时，无论是文本、二进制、PDF、归档还是图片，都只把规范化路径插入输入框，不读取、复制或 Base64 上传文件，因此不会被附件快照大小或格式限制拦截。agent 会根据任务自行选择读取、搜索、分段、转换或视觉工具。在 Windows 窗口中进入目标目录并点击“选择当前文件夹”，会把地址栏当前目录插入原光标处。目录在 cwd 内时使用相对 `@folder/`，在 cwd 外或当前没有 cwd 时使用绝对路径引用（例如 `@D:/shared/`），不会递归上传目录内容。没有本地路径的纯剪贴板图片，以及没有 Desktop 原生 bridge 的浏览器直连文件，仍使用现有附件快照流程。

Desktop 文件树中也可以右键文件或文件夹并选择“引用”。该动作不强制要求 cwd，会在输入框当前光标处插入可用的相对或绝对路径引用；文件夹保留尾部 `/`，文件不附加 `/`。两者都不会预读或上传内容，因此二进制文件和超大文件同样可以引用。

### Desktop 文件详情与标签页

在文件详情或文件标签上右键选择“在文件列表展示”，或按 `Ctrl+[`，可在当前工作区的文件列表中定位文件：自动展开父目录、滚动选中，并短暂放大高亮后恢复。重复定位会再次高亮；开启系统“减少动态效果”时只高亮、不缩放。文件在文件列表默认不显示的文件夹里（如 `.acecode`、`build`、`dist`）时，只显示通往它的那一串文件夹。工作区外的文件不执行此操作。

在 Desktop 文件树打开工作区内的文本文件后，详情页直接就是编辑器，不需要再点击“编辑”：普通文本和代码使用保留语法显色的轻量源码编辑器，Markdown 使用轻量所见即所得编辑器。界面不显示额外的编辑、保存或取消按钮；两种编辑器都支持 `Ctrl+S` 保存，保存会保留原文件的编码、BOM 和换行风格。工作区外的绝对文件仍可预览，但保持只读。

尚未保存的标签页显示实心大点。草稿会跟随标签页保留，切换标签或用详情面板右上角叉号隐藏面板都不会丢失；再次打开详情会恢复原标签、草稿和浏览器页面。只有在标签页上执行“关闭”“关闭其他”“关闭右侧”或“全部关闭”时才会移除标签。涉及未保存草稿时会提供“保存并关闭”“不保存”“取消”：批量保存只有在全部成功后才关闭页签，任一文件失败都会保留所有目标页签和失败草稿。文件在编辑期间被外部程序或 Agent 改动时，保存会提示冲突并保留当前草稿，不会静默覆盖磁盘内容。

标签栏旁的 `+` 菜单固定提供“终端”“浏览器”“侧边聊天”三个入口。侧边聊天使用独立输入草稿，不会改写主聊天输入框。

---

## 7. 斜杠命令

在输入框中以 `/` 开头输入命令，会自动弹出补全下拉菜单（支持按名称或描述模糊匹配）。

在 Desktop/Web 界面中，下拉菜单选择命令只会把文本插入输入框；按
`Enter` 提交时，`/init` 和 `/compact` 会走 daemon 的内置命令接口执行，
不会被当作普通聊天消息或 skill 调用。其他 skill 命令和未知 slash 文本仍按
普通消息路径处理。

### 内置命令

| 命令 | 说明 |
|------|------|
| `/help` | 显示所有可用命令列表 |
| `/clear` | 清空当前对话历史（开始全新对话） |
| `/compact` | 压缩对话历史（保留摘要，减少 token 占用） |
| `/login` / `/logout` | 登录、退出 ACECode 账号 |
| `/model` | 列出 `saved_models` 和登录账号的模型,当前生效的条目用 `*` 标记 |
| `/model <name>` | 切换到指定 `saved_models` 条目,仅本会话生效(不写盘) |
| `/model --cwd <name>` | 切换 + 持久化到当前工作目录(`<cwd_hash>/model_override.json`) |
| `/model --default <name>` | 切换 + 写回 `config.json` 的 `default_model_name` 字段 |
| `/config [tab]` | 打开英文全屏设置中心；可进入 `general`、`appearance`、`configuration`、`personalization`、`models`、`usage`、`archived`、`about` |
| `/config show` | 在对话区显示精简配置摘要（provider、模型、上下文窗口等） |
| `/tokens` | 显示本次会话的 token 用量 |
| `/resume` | 显示会话选择器，恢复历史会话 |
| `/mcp` | 打开能力中心并选中 MCP Servers 页签 |
| `/mcp list` | 列出所有 MCP 工具（按服务器分组） |
| `/mcp enable <name>` | 连接一个已禁用或连接失败的服务器 |
| `/mcp disable <name>` | 停止服务器并注销其工具 |
| `/mcp reconnect <name>` | 强制断开并重新连接服务器 |
| `/mcp help` | 显示 /mcp 子命令帮助 |
| `/skills` | 打开能力中心并选中 Skills 页签 |
| `/skills list` | 在对话区列出所有已安装的技能 |
| `/skills reload` | 重新扫描磁盘，加载新增或修改的技能 |
| `/skills help` | 显示技能系统使用说明 |
| `/connectors` | 打开能力中心并选中 Connectors 页签 |
| `/tools` | 打开能力中心并选中 Tools 页签 |
| `/websearch` | 查看搜索后端和探测到的网络地区 |
| `/websearch use domestic` | 本会话使用国内混合搜索：同时查 AnySearch、百度、搜狗、360，必应国际版补位 |
| `/websearch reset` | 恢复配置指定的搜索方式 |
| `/hooks` | 打开能力中心并选中 Hooks 页签 |
| `/init` | 让 LLM 分析当前仓库，自动生成或改进 `AGENTS.md`（详见下方小节） |
| `/history` | 列出当前工作目录的持久化输入历史（旧→新编号） |
| `/history clear` | 清空当前工作目录的输入历史（内存 + 磁盘） |
| `/exit` | 退出 acecode |

### TUI 设置与能力中心

`/config` 使用与主聊天相同的 FTXUI 事件循环。顶部页签固定为
`General / Appearance / Configuration / Personalization / Models / Usage /
Archived / About`。不带参数重新打开时会保留本进程上次的页签、筛选和选择状态；
`/config models` 这类显式深链会直接切到目标页。新进程从 General 开始。

General、Appearance 的单选和开关立即保存；Configuration、Personalization 与模型表单使用
`Ctrl+S` 显式保存。脏表单按 `Esc` 或切换页签时会出现 Save / Discard / Cancel。
`/model` 仍只控制当前会话，Models 页设置的是已保存配置和后续新会话的默认模型。

Skills、MCP Servers、Connectors、Tools、Hooks 位于独立能力中心。对应无参数命令直接点亮
目标顶部页签；`/skills list`、`/skills reload` 与带参数的 `/mcp` 子命令保持原文本/运行时语义。
列表页统一支持 `/` 聚焦筛选、方向键移动、`Tab` 切换控件、底部提示的单键动作和 `Esc` 返回聊天。

Connectors 的开关只改变启用状态，不会触发登录。若安装包或第三方连接器配置了
`hooks.on_startup`，ACECode 会在该用户数据目录第一次启动 daemon 时自动认证一次：
先把 `connector_first_start_auth_v1` 认领状态持久化，再启动所有已启用连接器的 helper；
之后无论重启、切换开关，还是模型返回 HTTP 400/401，都不会再次自动认证。为兼容旧配置，
`hooks.on_enable`、`hooks.on_auth_error` 和 `auth_error_scope` 仍会无损保存，但不再执行。

#### `/init` 的工作方式

配置了 provider 时，`/init` 会把一段分析指令作为 user 消息提交给 LLM（消耗一次对话轮次，token 用量会出现在计数器里）。LLM 会用 `file_read` / `glob` / `grep` / `bash` 等工具读取 `README`、`package.json` / `CMakeLists.txt` / `pyproject.toml` 等清单文件，最后通过 `file_write_tool` 写出 `AGENTS.md`。

三条分支：

- **首次运行**：目录下没有 `AGENTS.md` → LLM 从零生成。
- **改进模式**：`AGENTS.md` 已存在 → LLM 读完后用 `file_edit_tool` 做局部改动；如果内容已经够好会直接说"无需改动"，不会覆盖。
- **迁移模式**：只有 `CLAUDE.md` → LLM 以它为起点生成 `AGENTS.md`，不会删除或修改原文件（acecode 仍会把 `CLAUDE.md` 作为 fallback 读入）。

当没有配置 provider 时，`/init` 回落到写一个带 TODO 占位的静态骨架，方便你首次启动就能有文件可编辑；此时会在对话里标注"offline skeleton — no model is configured"。

在 Desktop/Web 中，这两条分支与 TUI 一样会显示系统提示：有 provider 时显示正在分析并把可见输入保留为 `/init`；无 provider 时直接显示已创建骨架或已有 `AGENTS.md` 的提示。

### 斜杠下拉菜单

输入 `/` 后，界面会在输入框上方弹出补全下拉菜单：

- 最多显示 8 个匹配项，优先匹配前缀，其次匹配名称或描述中的子串
- 用 `Up/Down` 或 `Ctrl+P/Ctrl+N` 上下选择
- `Enter` 或 `Tab` 确认选择（填入命令名，不会立即提交）
- `Escape` 关闭下拉菜单

---

## 8. Shell 直通模式

Shell 直通模式让你直接在 acecode 中执行 shell 命令，绕过 LLM，结果立即显示。

### 进入方式

在**空输入框**中输入 `!`，输入框提示符会变为 `! >`，表示进入 Shell 模式。

### 退出方式

- 按 `Escape` 退出 Shell 模式并清空输入
- 在空 Shell 输入框中按 `Backspace` 也会退出 Shell 模式

### 执行命令

在 Shell 模式下输入命令并按 `Enter`，命令会通过内置 bash 工具执行，输出结果会显示在对话区。

**示例：**
```
! > ls -la
! > git status
! > npm test
```

> 注意：Shell 模式下执行的命令同样受权限模式约束（除非是 Yolo 模式）。

---

## 9. 工具调用与权限确认

当 AI 决定调用某个工具（如写文件、执行命令等），acecode 会暂停并在界面底部显示确认提示：

```
[bash] command: rm -f temp.txt
yes / always / no: _
```

### 响应选项

| 输入 | 含义 |
|------|------|
| `y` 或 `yes` | **允许**本次执行 |
| `a` 或 `always` | **永久允许**此工具后续无需再次确认（本次会话内有效） |
| `n` 或其他 | **拒绝**此次执行 |
| `Escape` | 拒绝此次执行 |

### 只读工具无需确认

以下工具默认自动执行，不会弹出确认框：
- `file_read` — 读取文件内容
- `grep` — 搜索文件
- `glob` — 查找文件路径
- `AskUserQuestion` — AI 反向向你发起默认 1–10 道多选题（每题 2–4 个选项 + 自动追加的 "Other..." 自定义文本行，支持多选）。单次题目数量上限由 `ask.max_questions` 配置控制，合法范围为 1–50；超过上限时模型应自行分多次提问，系统不会自动拆分。弹出独占的多选 overlay，操作：↑/↓ 选项、Space 切换（仅多选）、Enter 提交、Esc 拒绝。拒绝时工具返回 `[Error] User declined to answer questions.`

### AskUserQuestion 题目数量配置

在 `config.json` 中可配置单次 AskUserQuestion 的题目上限：

```json
{
  "ask": {
    "max_questions": 10
  }
}
```

`ask.max_questions` 默认值为 10，允许范围为 1–50。超出范围的整数会被钳制到边界并记录配置警告；非整数会被忽略并保留默认值。默认值不会写入配置文件。单次请求超过上限时，工具返回错误并提示模型分批提问，不会由系统自动拆分或合并问答。

### 文本编辑与编码保护

`file_read` / `file_edit` / `file_write` 会把支持的文本文件解码为 UTF-8 并统一按 LF 交给模型处理；写回已有文件时会保留原始编码、BOM 和主导换行风格。当前支持 UTF-8、UTF-8 BOM、UTF-16LE/BE、GBK/CP936、GB18030。二进制或无法可靠识别的文本会在写入前被拒绝。

`file_read` 的结果末尾会带 `acecode-read-metadata`，其中包含编码、换行和可见行号范围等信息。`file_edit` 采用 Claude Code 风格的单一精确字符串替换接口：先读取文件，再用包含足够上下文的 `old_string` / `new_string` 编辑；如果没有命中，应重新读取当前内容后修正 `old_string`，而不是用 shell、Python 或 PowerShell 绕过安全写入。

写入前 ACECode 会检查新文本能否被目标编码表示；写入后会重新读回并比对规范化文本。如果 round-trip 校验失败，会自动恢复写入前的原始字节，并在错误中说明是否回滚成功。

### 安全保护

acecode 内置了若干安全规则，以下操作会被自动拒绝，即使在 Yolo 模式下也有保护：
- 写入 `.env` 文件
- 写入 `.git/` 目录
- 执行 `rm -rf /`

---

## 10. 权限模式

权限模式控制工具确认和模型 Shell 命令的沙盒边界。

| 模式 | 说明 |
|------|------|
| **Default（默认）** | 读工具和已知安全命令自动允许；安全命令优先进入只读沙盒，其余操作确认 |
| **Auto（自动模式）** | 自动编辑文件，沙盒可用时在沙盒内运行普通命令。其余可代批的请求由 [AI 审批](auto-review-mode.md)，沙盒关闭时也一样 |
| **Plan（计划模式）** | 安全命令优先使用只读沙盒；计划文件按既有规则编辑，其余写入或未知命令确认 |
| **Yolo** | 常规工具权限自动允许，不启用 Shell 沙盒（危险！） |

### 切换方式

- **TUI 中**：在空闲状态（非等待/非确认时）按 `Shift+Tab` 循环切换
- **命令行**：启动时加 `--yolo`/`--dangerous` 参数进入危险启动模式，会绕过权限和路径安全检查

切换后，对话区会显示当前模式名称和描述。

`/mode auto` 切换自动模式。旧值 `auto-review`、`accept-edits` 和 `acceptEdits` 继续接受，保存及 API 返回统一为 `auto`。
`/sandbox` 显示当前后端和边界；`/sandbox off`、`/sandbox on` 仅影响本会话。
沙盒不可用时，未知命令需要确认，自动模式下先由 AI 审批。Windows 使用免管理员文件写入限制，**不隔离网络**，
Everyone 或登录 SID 已有写权限的目录也可能仍可写；它不是容器或完整的恶意程序隔离环境。
模型需要在沙盒外执行时，须提交 `with_escalated_permissions=true` 和理由申请批准。
完整配置、命令规则与限制见 [沙盒说明](sandbox.md)。

---

## 11. 会话管理

acecode 会自动保存每次对话的完整历史，方便后续恢复。

### 会话自动保存

每次退出（无论是正常退出还是连续两次 Ctrl+C）时，会话都会自动保存。退出时终端会打印：

```
acecode: session <id> saved. Resume with: acecode --resume <id>
```

### 恢复会话

**方式一：命令行参数**
```bash
./acecode -r                 # 启动后打开会话选择器
./acecode --resume           # 恢复最近一次会话
./acecode --resume <id>      # 恢复指定 ID 的会话
```

**方式二：TUI 内恢复**
1. 输入 `/resume` 命令
2. 在弹出的会话选择器中用 `Up/Down` 选择历史会话
3. 按 `Enter` 确认恢复，`Escape` 取消

### 清除当前会话

使用 `/clear` 命令清空当前对话和历史，开始全新对话。

### 会话存储位置

会话文件保存在 `.acecode/projects/<cwd_hash>/` 目录下（基于当前工作目录的哈希值）。最多保留 50 个历史会话（可在配置文件中调整）。

### 上下文压缩

当对话历史较长，接近模型上下文窗口限制时：

- **自动压缩**：当前活动上下文达到模型标称窗口的 90% 时触发；95% 作为有效输入上限。判断会取服务端最近一次上报的 total token 与当前请求的即时估算两者中的较大值
- **手动压缩**：随时可以输入 `/compact` 主动压缩当前对话历史

压缩行为与 Codex 的本地 checkpoint 算法一致：模型会看到完整的有效历史和固定的 handoff prompt；生成摘要后，新的模型历史只保留最近的真实 user 消息（总计最多约 20,000 token）以及位于最后的、带 Codex 固定前缀的 summary user 消息。assistant、tool call、tool output 和 reasoning 的关键信息由摘要承接，不会原样复制到新模型历史。如果摘要请求本身超出上下文，acecode 每次只移除最旧的一条逻辑历史消息后重试，并始终保留 checkpoint prompt；若该项属于 tool call/output 对，会同步移除对应项，避免产生无效的孤立 tool 消息。

首次模型请求前，自动阈值估算会计入尚未写入历史的本轮 user 输入，但 compactor 只压缩此前已经记录的历史；压缩完成后才把本轮输入追加到 summary 后面。工具调用后的中途压缩则把 session、时间/CWD、hook、plan 和 todo 等动态上下文作为独立消息插在最后一个真实 user 消息之前，绝不会合并进 summary 或追加到 summary 后面。因此 pre-turn 请求以本轮 user 输入收尾，mid-turn 请求仍以原样的 Codex summary 收尾。

非流式压缩请求会保留 provider 的结构化错误。网络、timeout、明确的 overload，以及
HTTP 408、425、429、500、502、503、504、529 等可恢复且非上下文错误会无限重试：
本地间隔从 1 秒开始翻倍，最高 20 分钟，之后每 20 分钟重试一次；合法的
`Retry-After` 会覆盖当次本地间隔，但同样封顶 20 分钟。重试保持同一份压缩输入，
不会删除历史；只有明确的 context-overflow code 或强上下文长度错误才会移除最旧逻辑项，
并从 1 秒重新开始退避。普通 413、含糊的 payload/token 文本、认证失败和硬额度不足都
不会进入无限重试。

Desktop、Web 和 TUI 使用同一条串行压缩路径。压缩不会改写或截短人类可见 transcript；JSONL 会追加一个隐藏 checkpoint，记录替换后的模型历史和 compact-window 编号/标识，之后的消息继续追加。刷新、恢复和 fork 会从最新有效 checkpoint 恢复模型历史，再按顺序回放其后的消息。压缩失败时不会写 checkpoint，也不会通过无摘要截断来“抢救”请求。

压缩期间，TUI 会显示 `Compacting conversation...`：整段文字先使用高亮背景，然后默认背景从左右两端对称向中间收缩并循环。压缩产生的进度、checkpoint、摘要和警告仍会完整追加到 transcript；成功完成后，TUI 和 Web 会把同一次操作收成一条 `Context compacted`，可用 TUI 的 `Ctrl+E` / `Ctrl+O` 或 Web 的展开按钮查看全部原文。失败的压缩没有成功完成标记，因此进度和错误会保持展开可见。

当前 Chat Completions 类型 provider 使用上述本地算法。只有未来能够原生发送 compaction trigger 并验证 compaction response item 的 provider 才能启用服务端原生压缩。

### 网络中断与自动重试

正在运行的 OpenAI-compatible 或 Anthropic 模型请求遇到临时网络故障时，会保持当前任务
运行并重发同一个模型请求，不设重试次数上限。退避间隔为 1、2、4、8 秒……最高
20 分钟；达到上限后继续每 20 分钟重试。连接恢复后任务从当前模型步骤继续，已经完成并
保存的 ACECode 工具结果不会再次执行。

等待期间 TUI 会显示下一次重试时间，Web 会收到 `model_retry` 活动状态；这些提示不会写入
对话历史。若断线前已经流出部分回答、reasoning、usage 或工具参数，重试前会全部清除，
最终只保留成功尝试的输出。用户随时可以用现有 Stop / Ctrl+C 立即取消，即使当前正在等待
20 分钟也不需要等计时结束。

只有明确可恢复的网络/超时/服务过载错误会无限重试。HTTP 400/401/403、无效配置、
上下文超限、格式错误、硬额度或账单限制仍会立即报错。此机制只在 ACECode 进程存活期间
有效；关机、进程退出或操作系统终止后不会自动恢复等待中的请求。由 provider 自己管理远端
工具且副作用状态不明确的回合也不会被 ACECode 盲目重放。

---

## 12. Skills（技能扩展）

Skills 是用户自定义的工作流指令，存储为 Markdown 文件，acecode 启动时自动发现并注册为斜杠命令。

### 技能存放位置

```
~/.acecode/skills/ 或 ~/.agent/skills/
  <category>/
    <skill-name>/
      SKILL.md          # 必须 — 包含 YAML frontmatter 和指令正文
```

### 使用技能

```
/<skill-name>           # 直接激活技能
/<skill-name> 附加参数   # 激活技能并传入补充说明
```

**示例：**
```
/plan 为用户注册模块设计实现方案
```

### 管理技能

| 命令 | 说明 |
|------|------|
| `/skills` | 打开能力中心的 Skills 页签 |
| `/skills list` | 在对话区列出所有已安装技能（按分类分组） |
| `/skills reload` | 重新扫描磁盘（编辑完 SKILL.md 后使用） |
| `/skills help` | 显示技能系统使用帮助 |

### 创建技能

在 `~/.acecode/skills/<category>/<name>/SKILL.md` 或 `~/.agent/skills/<category>/<name>/SKILL.md` 中创建文件：

```markdown
---
name: my-skill
description: 这个技能的简短描述，供 AI 和下拉菜单展示
tags: [tag1, tag2]
---

# My Skill

... 给 AI 的详细指令内容 ...
```

`name` 字段会自动转为 kebab-case 作为斜杠命令名（如 `name: My Plan` → `/my-plan`）。

### 禁用/添加外部技能目录

在 `~/.acecode/config.json` 中：

```json
{
  "skills": {
    "disabled": ["my-skill"],
    "external_dirs": ["~/work/team-skills"]
  }
}
```

---

## 13. MCP 服务器

acecode 支持通过 MCP（Model Context Protocol）接入外部工具服务器，扩展 AI 的工具能力。支持三种传输方式：

- **`stdio`**（默认）：启动本地子进程，经由管道通信
- **`sse`**：旧版 HTTP + `text/event-stream` 双端点协议（`/sse` 收事件 + `/message` 发消息）
- **`http`**：2025-03-26 MCP Streamable HTTP 规范的单端点协议。每个 JSON-RPC 消息通过 POST 发到同一端点（默认 `/mcp`），响应可以是 `application/json` 或 `text/event-stream`；会话 ID 在首次 `initialize` 后通过 `Mcp-Session-Id` 响应头下发，后续每次请求都需要回传

### 配置格式

在 `~/.acecode/config.json` 中添加 `mcp_servers` 字段，每个键是你给服务器起的**名称**，值是该服务器的配置项。通过可选的 `transport` 字段选择传输方式，缺省为 `stdio`：

```json
{
  "mcp_servers": {
    "local-server": {
      "command": "<可执行程序路径>",
      "args": ["<参数1>"],
      "env": { "ENV_VAR": "value" }
    },
    "remote-server": {
      "transport": "sse",
      "url": "https://mcp.example.com",
      "sse_endpoint": "/sse",
      "auth_token": "<bearer token>",
      "headers": { "X-Team": "acecode" },
      "timeout_seconds": 30
    }
  }
}
```

**stdio 字段：**

| 字段 | 类型 | 必填 | 说明 |
|------|------|------|------|
| `command` | string | **是** | 要启动的 MCP 服务器可执行程序 |
| `args` | string[] | 否 | 命令行参数列表 |
| `env` | object | 否 | 注入到服务器进程的额外环境变量 |

**sse / http 字段：**

| 字段 | 类型 | 必填 | 说明 |
|------|------|------|------|
| `url` | string | **是** | 服务器基础 URL（`scheme://host[:port]`） |
| `sse_endpoint` | string | 否 | 端点路径。`sse` 传输默认 `/sse`；`http` 传输默认 `/mcp`（字段名复用，未来若冲突严重可能拆分） |
| `headers` | object | 否 | 额外请求头（敏感值不会出现在日志里） |
| `auth_token` | string | 否 | Bearer 令牌（日志仅输出 `auth: present`） |
| `timeout_seconds` | int | 否 | 请求超时，默认 30，允许 1–3600 秒 |

> 未含 `transport` 字段的旧版条目仍作为 stdio 处理，需要有效的 `command`。
>
> 服务器名称不能为空，也不能包含空白、控制字符或 `/`。公共服务器名称中的非字母数字字符按 `_HH` 编码，项目服务器使用独立的工具名前缀。模型使用工具清单中返回的名称，不应自行拼接名称。

### 公共配置与项目配置

公共配置仍保存在 `~/.acecode/config.json` 的 `mcp_servers` 字段中。项目可在自己的 `.acecode/mcp.json` 中保存以下内容：

```json
{
  "mcp_servers": {
    "project-search": {
      "command": "node",
      "args": ["/absolute/path/to/project-search.js"]
    }
  }
}
```

项目条目与公共配置叠加，同名条目由项目配置完整覆盖。项目条目设为 `"disabled": true` 时，也会覆盖同名公共服务器；删除项目条目后恢复继承公共配置。不同项目的同名服务器分别连接，工具调用不会跨项目串用。

从子目录启动时，ACECode 向上查找已有的项目 MCP 文件，并以最近的 Git 仓库或 worktree 根目录为边界；查找不会越入用户主目录。未找到项目文件时使用 Git 根目录，没有 Git 根目录则使用工作目录。设置页面的 MCP 区域可通过“配置范围”选择公共配置或已登记的项目，JSON 编辑器中只填写服务器名称到配置的映射，不包含文件外层的 `mcp_servers`。

### 校验与自动回退

ACECode 使用内置的配置 JSON Schema 校验原始 JSON。它描述客户端服务器配置；[MCP 2026-07-28 Schema](https://modelcontextprotocol.io/specification/2026-07-28/schema) 描述协议消息。本功能不变更当前 MCP 通信协议版本。

设置编辑器、HTTP API、TUI 配置编辑、通用配置保存，以及内置 Write/Edit/Patch 和网页文件编辑入口都会在写入已知 MCP 配置文件前校验。错误的字段类型、未知字段、传输必填项缺失等会拒绝整次修改，并返回字段路径和完整 Schema。设置页面可展开“查看配置 Schema”；校验失败时保留编辑草稿和已保存的有效配置。

每个配置文件旁保存独立的 `.mcp-last-good` 快照，例如 `.acecode/mcp.json.mcp-last-good`。启动或重新加载前会再次校验；外部编辑导致配置无效时，先重新校验快照，再恢复该范围上次有效的配置。公共配置仅恢复 MCP 部分，其他设置保持原值；无效原文归档到相邻的 `config-backups/invalid/`。没有有效快照时返回校验错误，不启动无效配置中的服务器。快照也可能包含认证信息，不要提交到版本库。

外部程序或 shell 直接写文件无法在写入前由 ACECode 拦截，这类修改由启动或重新加载校验处理。`/mcp enable`、`disable`、`reconnect` 是当前项目的运行时操作；需要持久保存启用状态时使用设置或 MCP 管理界面。

### 配置示例

**示例一：使用 npx 启动 Node.js MCP 服务器**

```json
{
  "mcp_servers": {
    "filesystem": {
      "command": "npx",
      "args": ["-y", "@modelcontextprotocol/server-filesystem", "/path/to/allowed/dir"]
    }
  }
}
```

**示例二：启动本地可执行文件并传入 API Key**

```json
{
  "mcp_servers": {
    "my-search": {
      "command": "/usr/local/bin/mcp-search-server",
      "args": ["--port", "0"],
      "env": {
        "SEARCH_API_KEY": "sk-xxxx",
        "LOG_LEVEL": "warn"
      }
    }
  }
}
```

**示例三：同时配置多个 MCP 服务器（混合 stdio 与远端）**

```json
{
  "mcp_servers": {
    "filesystem": {
      "command": "npx",
      "args": ["-y", "@modelcontextprotocol/server-filesystem", "~/projects"]
    },
    "github": {
      "command": "npx",
      "args": ["-y", "@modelcontextprotocol/server-github"],
      "env": {
        "GITHUB_PERSONAL_ACCESS_TOKEN": "ghp_xxxx"
      }
    },
    "remote-sse": {
      "transport": "sse",
      "url": "https://mcp.internal.example.com",
      "sse_endpoint": "/sse",
      "auth_token": "sk-internal-xxxx",
      "headers": { "X-Project": "acecode" }
    },
    "remote-http": {
      "transport": "http",
      "url": "https://mcp-streamable.example.com"
      // sse_endpoint 省略时对 http 传输默认为 "/mcp"
    }
  }
}
```

### 工作原理

acecode 启动时按 transport 连接每个配置的 MCP 服务器：

1. **stdio**：启动子进程并注入 `env` 环境变量，通过管道完成 MCP 握手
2. **sse**：建立到 `url + sse_endpoint`（默认 `/sse`）的 SSE 流，从 `endpoint` 事件拿到消息端点，完成 MCP 握手
3. **http（Streamable HTTP）**：POST `initialize` 到 `url + sse_endpoint`（默认 `/mcp`），从响应头读取 `Mcp-Session-Id`，后续每个 JSON-RPC 消息都带上该 session 头
4. 获取服务器暴露的工具列表，注册为 `mcp_<服务器名>_<工具名>` 形式
5. AI 可以像使用内置工具一样调用这些 MCP 工具

单个服务器连接失败不会影响其他服务器，会记录日志并跳过。ACECode 发出的 HTTPS 请求不校验服务器证书，没有对应的设置项；配置里的 `validate_certificates` 与 `ca_cert_path` 已废弃并被忽略。

### 启动时状态显示

如有配置的 MCP 服务器，启动后对话区会显示连接情况：

```
[MCP] Connected 2 server(s), registered 8 external tool(s).
```

若某个服务器连接失败，可在 `<数据目录>/logs/tui_YYYY_MM_DD.log` 中查看详细错误信息（默认数据目录为 `~/.acecode`）。

### 管理 MCP 连接

启动后可以用以下子命令管理 MCP 服务器：

| 命令 | 说明 |
|------|------|
| `/mcp` | 列出所有服务器、状态（connected/disabled/failed）、transport 类型和工具数 |
| `/mcp list` | 列出所有 MCP 工具，按服务器分组，含工具名和描述 |
| `/mcp enable <name>` | 重新连接某个 disabled 或 failed 的服务器 |
| `/mcp disable <name>` | 停止某个服务器的子进程/连接，并从工具注册表中注销其工具 |
| `/mcp reconnect <name>` | 强制断开后重新连接（配置更新或进程崩溃后使用） |
| `/mcp help` | 显示子命令帮助 |

---

## 14. 配置文件详解

配置文件路径：`~/.acecode/config.json`

```json
{
  "provider": "copilot",
  "openai": {
    "base_url": "http://localhost:1234/v1",
    "api_key": "your-api-key",
    "model": "your-model-name",
    "stream_timeout_ms": 666000
  },
  "copilot": {
    "model": "gpt-4o"
  },
  "context_window": 128000,
  "max_sessions": 50,
  "skills": {
    "disabled": [],
    "external_dirs": []
  }
}
```

| 字段 | 类型 | 说明 |
|------|------|------|
| `provider` | string | `"copilot"`、`"openai"` 或 `"anthropic"` |
| `openai.base_url` | string | OpenAI 兼容 API 的地址 |
| `openai.api_key` | string | API 鉴权密钥 |
| `openai.model` | string | 使用的模型名称 |
| `openai.stream_timeout_ms` | number | 旧式 OpenAI 配置和未显式设置超时的 HTTP provider 请求超时，单位毫秒，默认 `666000` |
| `copilot.model` | string | Copilot 模型名（默认 `gpt-4o`） |
| `context_window` | number | 上下文窗口大小（token 数），通常自动解析 |
| `max_sessions` | number | 最多保留的历史会话数（默认 50） |
| `skills.disabled` | array | 禁用的技能名称列表 |
| `skills.external_dirs` | array | 额外的技能扫描目录 |
| `input_history.enabled` | boolean | 是否持久化按工作目录的 ↑/↓ 输入历史（默认 `true`） |
| `input_history.max_entries` | number | 每个工作目录保留的历史条数上限（默认 10） |

运行 `./acecode configure` 可以通过交互式向导修改配置。

OpenAI 兼容网关或 Anthropic 模型如果推理时间很长、连接容易在固定超时附近中断，可以把全局或单个 `saved_models` 条目的 `stream_timeout_ms` 调大。例如：

```json
{
  "openai": {
    "base_url": "https://gateway.example.com/v1",
    "api_key": "sk-...",
    "model": "slow-model",
    "stream_timeout_ms": 3000000
  },
  "saved_models": [
    {
      "name": "slow-gateway",
      "provider": "openai",
      "base_url": "https://gateway.example.com/v1",
      "api_key": "sk-...",
      "model": "slow-model",
      "stream_timeout_ms": 3000000
    },
    {
      "name": "claude",
      "provider": "anthropic",
      "base_url": "https://api.anthropic.com/v1",
      "api_key": "sk-ant-...",
      "model": "claude-model-id",
      "stream_timeout_ms": 3000000,
      "request_headers": {
        "anthropic-beta": "{env:ANTHROPIC_BETA_HEADER}"
      }
    }
  ],
  "default_model_name": "slow-gateway"
}
```

也可以在启动前设置环境变量 `ACECODE_OPENAI_STREAM_TIMEOUT_MS`，它会覆盖旧式 `openai.stream_timeout_ms` 默认值；未在 `saved_models` 中显式设置 `stream_timeout_ms` 的 OpenAI 或 Anthropic 条目会使用该全局值。

如果 OpenAI 兼容或 Anthropic 流式请求因为客户端超时失败，ACECode 会丢弃该连接已经产生的临时输出，重新建立新的请求并继续重试；timeout 重试没有固定次数上限，直到某次请求成功、用户中断或进程退出为止。非 timeout 的临时 HTTP/网络错误仍使用有限重试策略。TUI 配置向导里 Anthropic 模型 id 需要手动输入；Desktop/Web 的「探测模型」支持 Copilot、Grok、OpenAI-compatible `/models` 和 Anthropic `/v1/models`。

---

## 15. 常见问题

### Q: 启动后显示 "Authenticating with GitHub Copilot..."

这是正常的首次认证流程。按照界面提示，在浏览器中打开链接并输入验证码即可。认证完成后 token 会自动保存，以后启动直接使用。

### Q: AI 正在回复，我能中断它吗？

可以。按 `Escape` 键即可中止当前的 AI 响应或工具执行。

### Q: 如何退出 acecode？

输入 `/exit` 命令，或连续按两次 `Ctrl+C`（间隔在 1 秒以内）。第一次 `Ctrl+C` 只会清空当前输入并在底部提示 `Press ctrl+c again to exit`。

### Q: 对话历史太长导致 token 超限怎么办？

- acecode 会自动在接近上下文限制时触发压缩
- 也可以主动输入 `/compact` 手动压缩
- 若要完全清空历史重新开始，使用 `/clear`

### Q: 如何切换模型？

使用 `/model <模型名>` 命令，例如：
```
/model claude-3.5-sonnet
/model gpt-4o
```

### Q: 工具确认弹窗总是出现，能否减少干扰？

- 按 `a`（always）可以让该工具在本次会话内不再确认
- 按 `Ctrl+P` 切换到 **AcceptEdits** 模式，文件操作会自动通过
- 若完全不想要确认，切换到 **Yolo** 模式（或启动时加 `--yolo`）

### Q: 日志文件在哪里？

普通 TUI 运行时会按本地日期滚动写入
`<数据目录>/logs/tui_YYYY_MM_DD.log`，记录详细的调试信息。默认数据目录为
`~/.acecode`；若已配置数据目录重定向，则使用重定向后的目录。已有工作区中的
`acecode.log` 会被保留，但新的 TUI 不再创建或追加该文件。启用 TUI 输入追踪的
调试构建会将高频鼠标和选区记录另写到
`<数据目录>/logs/tui_input_trace_YYYY_MM_DD.log`，同样不会写入工作区。

Daemon 模式按日期滚动写到 `<数据目录>/logs/daemon_YYYY_MM_DD.log`（详见第 16 章）。

---

## 16. Daemon 模式（HTTP / WebSocket 后台服务）

ACECode 除了 TUI 直接交互，还可以以**后台守护进程**形式运行，对外暴露 HTTP +
WebSocket 接口。这样可以：

- 用即将到来的 Web UI 在浏览器里聊天（见 `add-web-chat-ui` change）
- 在远程服务器上跑 daemon，本地用 `curl` / `wscat` 发请求
- 让 CI / 脚本通过 HTTP 接口驱动 ACECode

### 16.1 三种启动形态

| 形态 | 命令 | 适用场景 |
|---|---|---|
| **前台** | `acecode daemon --foreground` | 调试 — 阻塞当前终端，日志同时输出到 stderr |
| **detach 后台** | `acecode daemon` | 个人本地用 — 启动后立即返回，daemon 在后台跑 |
| **Windows 服务** | `acecode service install` + `service start` | 服务器 / 云 VM — 开机时早于登录框启动 |

`daemon` 三种形态最终都进同一个 `run_worker()` 主流程，区别只在进程启动方式
和日志去向。`acecode daemon start` 继续作为显式兼容别名。没有传 `--cwd`
时，daemon 使用执行命令时的当前目录；需要指定其他 workspace 时可传
`--cwd=<PATH>`。

### 16.2 detach 模式生命周期

```bash
./acecode daemon                # 起后台进程，5 秒内确认 pid 和 port 文件出现
./acecode daemon status         # {pid, port, guid, last_heartbeat_age_ms}
./acecode daemon stop           # 优雅 SIGTERM，最多等 10 秒
```

启动成功后，控制台会打印可直接在浏览器打开的完整 Web UI 地址：

```text
daemon started pid=18204
Web UI: http://127.0.0.1:12399/
```

地址中的端口是 worker 最终采用的实际端口，因此也会正确反映
`--port=<N>` 或 `web.port` 覆盖。前台模式会在 Web listener 日志中打印同样的
完整 HTTP 地址。

后台进程会写：

- `~/.acecode/run/daemon.pid` — 进程 id
- `~/.acecode/run/daemon.port` — HTTP 端口（未配置时固定 12399）
- `~/.acecode/run/daemon.guid` — 唯一标识（互斥 + 事后追溯）
- `~/.acecode/run/heartbeat` — JSON `{pid, guid, timestamp_ms}`，每 2 秒重写
- `~/.acecode/run/token` — 鉴权 token（文件权限 0600 / Windows 仅当前用户 ACL）

**GUID 互斥**：第二次 `daemon` / `daemon start` 会被拒：
```
daemon already running (pid=18204); stop it first or check `acecode daemon status`
```

### 16.3 Windows 服务安装（推荐云 VM 场景）

服务身份固定为 **LocalSystem**，**无需输入用户密码**。开机即起，比登录框还早。

```powershell
# 必须在管理员 PowerShell 执行
.\acecode.exe service install
# 输出：
#   AceCodeService installed (auto-start, LocalSystem identity)
#   Data dir: %PROGRAMDATA%\acecode\
#   Run `acecode service start` to start it now (or it will auto-start on next reboot).

.\acecode.exe service start         # 立即起服务
.\acecode.exe service status        # state: running, pid: 12345
.\acecode.exe service stop          # 发停止信号
.\acecode.exe service uninstall     # 先 stop 再注销
```

**重要：服务模式数据目录在 `%PROGRAMDATA%\acecode\`，与 TUI 用户的
`~/.acecode/` 是两套**。意味着：

- TUI 写的会话 / 配置 / memory，服务模式 daemon 看不见
- 服务模式 daemon 通过 WebUI 创建的会话，TUI 也读不到
- 这是 v1 的设计取舍 — 多用户隔离 / 用户身份 impersonate 都被推迟

**升级二进制不需重输密码**：因为根本没存密码，只要替换 exe 文件然后
`acecode service stop && acecode service start` 即可。

### 16.4 鉴权与 token

每次启动随机生成 32 字节 token，写到 `<数据目录>/run/token`。

| 场景 | 是否需要 token |
|---|---|
| `127.0.0.1` / `::1`（loopback）客户端 | 可选 — 本机进程已经在信任域内 |
| 通过远程 Web 反向代理到达的客户端 | **必须**，包括 `/api/health` 和 WebSocket |

携带方式：

```bash
TOKEN=$(cat ~/.acecode/run/token)        # service 模式下是 %PROGRAMDATA%\acecode\run\token

# HTTP header
curl -sH "X-ACECode-Token: $TOKEN" http://127.0.0.1:12399/api/health

# WebSocket query
wscat -c "ws://127.0.0.1:12399/ws/sessions/<sid>?token=$TOKEN"
```

YOLO / `-dangerous` 下不会启动远程反向代理；daemon 仍可以本地启动，
但始终只监听 `127.0.0.1`。

### 16.5 端口配置

没有 CLI 和配置覆盖时，daemon 地址固定为 `127.0.0.1:12399`，端口被占时
直接启动失败，不会扫描或随机改用其他端口。可改 `~/.acecode/config.json`
（service 模式下是 `%PROGRAMDATA%\acecode\config.json`）的 `web.port` 及远程代理配置：

```json
{
  "web": {
    "enabled": true,
    "bind": "127.0.0.1",
    "port": 12399,
    "remote_enabled": false,
    "remote_port": 0
  }
}
```

端口优先级为 `daemon --port=<N>` > 显式 `web.port` > 默认 `12399`。
已有配置若明确写了 `"port": 28080` 会继续使用 `28080`；需要迁移回旧地址时
也可显式保留该值。

Desktop/Web 管理界面的“设置 > 常规”底部提供“远程 Web 模式”。开启后，
ACECode 会启动一个独立的反向代理子进程，把外部连接转发到仍在
`127.0.0.1` 上的 daemon。切换时不会重绑 Crow，daemon 进程、本地端口、token、
现有会话和正在执行的任务都不受影响。界面的连接下拉框
会把当前计算机名放在第一项并默认选中，其余可用网卡 IP 地址继续作为备选；
然后可使用“复制连接”复制完整的 token URL。关闭时只停止代理子进程。

`web.remote_port` 为 `0` 时会先尝试 daemon 端口的相邻端口，再由系统选择
可用端口；设为非零值时则是固定代理端口，被占用会导致开启失败。因为
本地 daemon 已经监听 `127.0.0.1:web.port`，外部 wildcard 代理不能与它共用
同一端口。

复制出的连接包含 daemon 访问 Token，**请勿将此连接公开给别人**。代理绑定到
`0.0.0.0` / `::` 只表示 ACECode 接受外部连接，不会自动修改 Windows/macOS/Linux
防火墙、路由器端口转发、云安全组或 NAT。跨公网使用时，优先通过可信 VPN，
并在上游配置 HTTPS；直接使用 HTTP 会让同一网络中的监听者
有机会看到 bearer token。

远程客户端访问 `/api/health`、其他 API 和 WebSocket 时都必须携带正确
token。危险模式（`--yolo` / `-dangerous`）下不能开启远程 Web 模式。

**daemon 端口被占仍会直接拒启**，不 retry / 不 fallback。日志会提示：
```
[web] port 12399 may be in use — change web.port in config.json
or stop the conflicting process; daemon will not retry
```

### 16.6 与 TUI 同时跑（同一目录）

支持。Daemon 与 TUI 各自维护独立的 session 文件（文件名带 pid 后缀，
`<id>-<pid>.jsonl`），互不干扰。但**不**共享会话内容 — 浏览器看到的会话
和 TUI 看到的是两套（即使在 TUI 模式下 daemon 也用 `~/.acecode/`）。

### 16.7 完整 HTTP / WebSocket 协议参考

详见 [`docs/daemon-api.md`](daemon-api.md) — 包含所有 HTTP 路由
（`/api/health` / `/api/sessions` / `/api/skills` / `/api/mcp` 等）、
WebSocket 消息类型（`Token` / `ToolStart` / `PermissionRequest` / `Done` 等）、
重连+回放协议、退出码对照表。
