# 插件

插件是一个文件夹：一份说明文件，加上按约定放置的组件。插件本身不提供新能力，它把 ACECode 已有的几种组件打包在一起，让别人一次装好、一次删干净，也能整体升级。

ACECode 的插件目录约定与 Claude Code 相同：Claude Code 插件大多可以直接装进来，写给 ACECode 的插件放进 `.claude-plugin/` 后 Claude Code 也能读到。

## 该用哪种组件

| 想要 | 组件 | 位置 |
|---|---|---|
| 让模型学会一套做事流程 | 技能 | `skills/<名字>/SKILL.md` |
| 用户输入 `/插件名:命令` 触发一段固定提示 | 命令 | `commands/<名字>.md` |
| 在某个时机自动检查、补上下文或拦截 | 钩子 | `hooks/hooks.json` |
| 让模型调用外部系统 | MCP 服务器 | `.mcp.json` |
| 一轮对话结束时在窗口上播放动画 | 特效（ACECode 独有） | `effects/*.html` |
| 在某个聊天软件里收发消息、驱动会话 | 消息通道（ACECode 独有） | 根目录 `channel-platform.json` |
| 让用户能开关或填写的设置 | 选项 | 说明文件的 `userConfig` |
| 设置页上的按钮（打开网页、登录、测试连接） | 设置页按钮（ACECode 独有） | 说明文件的 `settingsActions` |

一条原则：ACECode 不把第三方代码加载进自己的进程。插件里要运行的东西都作为子进程运行（钩子、stdio MCP 服务器、消息通道的连接程序），或者放进隔离的网页框里（特效）。

## 示例：烟花

ACECode 预装一个示例插件「烟花」（源文件在 `assets/seed/plugins/fireworks/`）。打开 侧栏「插件」（或 设置 > 集成 > 插件） > 烟花 > 设置 > 每轮结束放烟花，之后你发起的每一轮对话结束时，窗口上会放一场烟花。

```
fireworks/
├── .acecode-plugin/plugin.json   说明文件：选项 celebrate + 特效 fireworks
├── effects/fireworks.html        特效页面
└── README.md
```

用户卸载预装插件后，ACECode 不会再把它装回来。

## 说明文件

查找顺序，找到第一份就停，不合并：

1. `.acecode-plugin/plugin.json`
2. `.claude-plugin/plugin.json`
3. `.codex-plugin/plugin.json`
4. 根目录 `plugin.json`，必须带 Agent Plugins 的 `$schema`

都没有时，只要有 `skills/`、`commands/`、`agents/`、`hooks/hooks.json` 或 `.mcp.json`，也当作插件，名字取文件夹名。

| 字段 | 说明 |
|---|---|
| `name` | 必填。小写字母、数字、连字符，字母开头，最长 64。大小写或下划线会被规整并给出警告。`btw`、`side`、`turn`、`acecode`、`inline` 是保留名 |
| `version` / `description` / `author` / `homepage` / `repository` / `license` / `keywords` | 元数据 |
| `skills` / `commands` / `agents` | 在约定目录之外追加的路径。必须在插件目录内，`..`、绝对路径、经链接跳出都会被拒绝 |
| `hooks` / `mcpServers` | 追加的文件路径，或直接内联 |
| `userConfig` | 选项，写法同 Claude Code |
| `displayName` | ACECode 扩展：设置页显示的名字 |
| `effects` | ACECode 扩展：特效，见下 |
| `settingsActions` | ACECode 扩展：设置页按钮，见下 |

**图标**：在插件根目录放一张 `icon.png`（或 `icon.webp`、`icon.jpg`），插件页就用它代替统一的插头图标，说明文件不用写。Codex 插件先用 `interface.logo`，再用 `interface.composerIcon`。建议 256×256 以上的方图，自带圆角和透明底；上限 1 MB。只认 PNG / JPEG / GIF / WebP，不支持 SVG：浏览器直接打开 SVG 时能执行里面的脚本。没有图标、图坏了时显示插头。查找在 [plugin_icon.cpp](../src/base/plugins/plugin_icon.cpp)，读取在 [plugin_icon_image.cpp](../src/adapters/plugin_install/plugin_icon_image.cpp)，页面按版本缓存（`web/src/lib/pluginIcon.js`）。

`displayName`、`effects` 和 `settingsActions` 只在 `.acecode-plugin/plugin.json` 里生效。`lspServers`、`outputStyles`、`channels`、`apps`、`dependencies` 会被忽略，并在兼容性报告里列出。

## 组件

### 技能

格式与普通技能相同。插件技能的名字和命令都带前缀：`<插件名>:<技能名>`。普通技能的命令名规则不变。

技能正文里的 `${CLAUDE_PLUGIN_ROOT}`、`${CLAUDE_PLUGIN_DATA}`、`${CLAUDE_SKILL_DIR}`、`${user_config.KEY}` 在读取时替换成实际值（`skill_view` 与显式注入都会替换）。

### 命令

`commands/**/*.md` 进入与 opencode 命令相同的命令表，子目录用冒号连接：`commands/git/commit.md` 是 `/<插件名>:git:commit`。参数按 Claude Code 的规则展开：

- `$ARGUMENTS`：整串参数。
- `$ARGUMENTS[0]`、`$0`：第一个参数，从 0 开始计。
- 正文里没有任何占位符时，在末尾追加 `ARGUMENTS: <参数>`。

插件的命令和技能在输入框的 `/` 菜单里单独列在「插件」一组（无工作区时列全局启用的插件）；同名时只列命令，敲出来执行的也是命令。消息通道里发 `/h` 能看到同一批指令，直接发 `/<插件名>:<名字> 参数` 就能用，见 [channels.md](channels.md)；带命令补全的外部平台，输入 `/` 时也会列出全局启用插件的指令。

### 钩子

插件钩子以 `plugin` 来源出现在 设置 > 钩子 里，和其它钩子一样要用户信任后才运行。来源标识是 `plugin:<插件名>`，与安装目录无关：升级后定义原文没变，原来的信任继续有效；定义变了回到待信任。

在插件页安装（官方插件、上传、从 Claude Code 导入）带钩子的插件，装好后当场弹出确认，列出每条钩子实际运行的命令：点「信任」这些钩子从此生效，点「暂不信任」插件照常可用、钩子不运行。还有钩子没信任的插件在列表里标着「钩子待信任」，详情右上角有「信任钩子」。ACECode 不按来源自动信任，官方插件也要点这一下。命令行用 `acecode plugin add --trust-hooks` 或 `acecode plugin trust <插件名>`。

执行时：

- 命令里的 `${CLAUDE_PLUGIN_ROOT}` 等变量先替换（Windows 的 `cmd.exe` 不会展开它们）。
- 环境变量：`ACECODE_PLUGIN_ROOT`、`ACECODE_PLUGIN_DATA`、`ACECODE_PLUGIN_NAME`，别名 `CLAUDE_PLUGIN_ROOT`、`CLAUDE_PLUGIN_DATA`、`PLUGIN_ROOT`、`PLUGIN_DATA`，每个选项的 `ACECODE_PLUGIN_OPTION_<KEY>` 与 `CLAUDE_PLUGIN_OPTION_<KEY>`，以及 `CLAUDE_PROJECT_DIR`（会话目录）。
- 插件在注册表重建前被停用或卸载的，钩子不再执行。

其余规则与普通钩子相同，见 [hooks.md](hooks.md)。注意钩子输入里的 `tool_name` 是 ACECode 原生名（`bash`、`file_edit`），不是 Claude 的 `Bash`。

### MCP 服务器

`.mcp.json` 接受 Claude 的两种写法（`{"mcpServers": {...}}` 或服务器直接放顶层）和 ACECode 自己的写法。加载时翻译：`type` 转 `transport`，`http` / `sse` 的 URL 拆成地址和路径，`${CLAUDE_PLUGIN_ROOT}` 等变量直接替换进 `command` / `args` / `env` / `url`。

插件服务器只在运行时合并（`host_mcp_config`），不写回 `config.json`。名字是 `<插件名>:<服务器名>`；用户自己配置了同名服务器时，用户的优先。headless 默认不接入插件服务器，要用 `--enable-mcp <插件名>:<服务器名>` 点名。

### 特效

```json
"effects": [
  { "name": "fireworks", "page": "./effects/fireworks.html", "on": "Stop", "durationMs": 4500, "option": "celebrate" }
]
```

- `on` 目前只支持 `Stop`：你在某个会话里发出消息，这一轮正常完成且有回复，结束时你还开着这个会话。切到别的会话后才结束的回合、子代理与后台任务唤醒的回合、刷新或加载历史，都不会播放。
- `durationMs` 500 到 15000 毫秒。
- `option` 指向一个布尔选项，关着时不播放；不写就每次都播放。
- 页面放在盖满窗口、点击穿透、只允许脚本的隔离框里（`sandbox="allow-scripts"`），宿主把禁止一切网络请求的 CSP 作为文档第一个元素注入。页面必须是单个 HTML 文件，背景保持透明。daemon 以纯文本返回页面内容，浏览器直接打开那个地址也不会在 daemon 源下执行。
- TUI 没有特效。

### 消息通道

插件根目录放一份 `channel-platform.json`（格式与协议见 [channel-platform-plugin.md](channel-platform-plugin.md)），这个插件就带一个消息通道：

```
my-chat/
├── .acecode-plugin/plugin.json   名字、选项（账号、地址等）
├── channel-platform.json         通道清单：平台名、卡片名、要启动的程序
└── bin/connector                 连接程序（常驻子进程，标准输入输出每行一个 JSON）
```

- 插件装好并在全局启用后，设置 > 集成 > 消息通道 里立刻多出这个平台的卡片，不用重启 ACECode，也不用钩子或命令把连接程序拷到别处。插件详情右上角的「去连接」直接跳到那里。
- 用户点「连接」之后才运行连接程序。工作目录是插件的安装目录，环境变量与钩子相同：`ACECODE_PLUGIN_ROOT`、`ACECODE_PLUGIN_DATA`、`ACECODE_PLUGIN_NAME`、每个选项的 `ACECODE_PLUGIN_OPTION_<KEY>`，以及对应的 `CLAUDE_*` 别名。连接程序直接从这些变量读账号等选项，不需要另外的配置文件。
- 用户改了插件选项、插件升级到新版本：正在运行的连接程序停掉，按新值重新启动，之前连着的自动连回。
- 停用或卸载插件：连接断开，卡片消失；通道的配置与授权名单留在 `<数据目录>/channels/<平台名>/`，重新启用后接着用。
- 通道属于整个 ACECode，只看全局层的启用状态，不随工作区变化。
- 清单有问题（`schema` 不对、`command` 指向的文件不存在、平台名与内置平台重名）时插件其余部分照常安装，通道不出现，兼容性报告的「需要作者修改」里写明原因。
- 平台名与 `<数据目录>/connectors/` 里的清单相同时，插件里的生效。
- 同一个包要在 Windows 和其它系统上都能用时，清单里加 `commandWindows`（`.exe` / `.cmd` / `.bat`）：无扩展名的脚本在 Windows 上启动不了。
- 卡片的名字和一句说明可以交给用户改：清单写 `description` 作默认说明，`labelOption` / `descriptionOption` 指向 `userConfig` 里的选项。用户在插件详情里填了，卡片就用填的；清空就回到清单里的默认值。只有这两个被点名的选项值会出现在通道状态和日志里。
- 连接程序可以声明流式回复与卡片（权限确认、提问、命令菜单等），IM 据此做打字机效果和可点的按钮；不声明就照旧收纯文字。协议见 [channel-platform-plugin.md](channel-platform-plugin.md) 的「Rich messages」，可运行的例子是 [scripts/channel_lab](../scripts/channel_lab/README.md)。

连接程序要保存登录状态、日志等，写 `${ACECODE_PLUGIN_DATA}`，不要写安装目录（每次升级都换新目录）。

清单的 `liveOptions` 列出的选项（登录后由连接程序回填的账号名之类）改了不重启连接程序，改由 `configure` 告诉它；连接程序也可以发 `set_options` 事件把选项交还给 ACECode。见 [channel-platform-plugin.md](channel-platform-plugin.md)。

### 设置页按钮

写给插件作者的分步说明（从「开关冒充按钮」迁移、外部浏览器登录怎么交还结果等）见 [plugin-settings-guide.md](plugin-settings-guide.md)。

```json
"settingsActions": [
  { "id": "console", "title": "打开管理后台", "kind": "url", "url": "https://example.com/console" },
  { "id": "relogin", "title": "重新登录", "kind": "connector", "action": "login" },
  { "id": "probe", "title": "测试连接", "kind": "command", "command": "bin/tool", "commandWindows": "bin/tool.cmd", "args": ["probe"] },
  { "id": "helper", "title": "打开本机配置页", "kind": "command", "command": "bin/tool", "args": ["setup"], "resident": true }
]
```

插件详情「设置」页签最上面一排按钮（只有按钮、没有选项的插件也有这个页签）。每项有 `id`（小写字母、数字、连字符，最长 32）、`title`、`kind`，最多 8 个；`hidden: true` 的不画按钮。

| kind | 点了之后 |
|---|---|
| `url` | 在系统浏览器打开 `url`（只收 http / https） |
| `connector` | 把 `action` 交给这个插件正在运行的消息通道连接程序（协议里的 `action` 请求）；没连接时提示先连接 |
| `command` | 运行插件里的程序，见下 |
| `page` | 在对话框里打开插件自带的网页配置页，见下 |

`command`：`command` / `commandWindows` 是插件内的相对路径（规则同通道清单），`args` 最多 32 个，里面的插件变量照常替换（不含敏感选项）。第一次点之前弹框列出实际要运行的命令，用户点「运行」才运行；记下的是定义（命令、Windows 命令、参数、是否常驻）的指纹，插件升级后定义变了会再问一次。确认在服务端核对，模型没有工具能触发或确认。按钮只在本机直连时可用（程序在这台电脑上运行）。

程序的工作目录是插件目录，环境变量与钩子相同（含敏感选项的值），另加 `ACECODE_PLUGIN_ACTION`（动作 id）。标准输入一行 JSON `{"action", "args", "run_id"}` 后关闭；标准输出每行一个 JSON 事件，其它行忽略，标准错误丢弃：

| 事件 | 作用 |
|---|---|
| `{"event":"set_options","options":{...}}` | 写插件选项（只能写本插件声明过的键，值没变什么都不做） |
| `{"event":"open_url","url":"https://..."}` | 在点按钮的那台电脑的浏览器里打开 |
| `{"event":"notify","text":"...","level":"ok"}` | 页面提示一句（`level` 取 `info` / `ok` / `error`，最长 500 字节） |
| `{"event":"result","ok":true,"message":"..."}` | 结果；有它时以它的 `ok` 为准，否则看退出码 |

默认一次性运行，60 秒超时（`timeoutMs` 1 秒到 10 分钟），运行中按钮转圈。`resident: true` 是常驻程序（比如插件自己的本机配置页服务）：不限时，按钮旁边多一个「停止」；再点一次先结束旧的再起新的；插件停用、卸载或 ACECode 退出时结束。外部浏览器里的页面不直接调 ACECode 的接口，把结果交给插件自己的常驻程序，由它经标准输出 `set_options` 交还。

#### 插件网页配置页

```json
{ "id": "settings", "title": "配置页", "kind": "page", "page": "ui/settings.html", "externalOrigins": ["https://sso.example.com"] }
```

`page` 是插件内的一个 `.html` 文件（最大 1 MiB，单文件：样式、脚本、图片都内联）。点按钮后在对话框里打开，页面放在只允许脚本、表单和弹框的隔离框里：源是不透明的，拿不到 ACECode 页面的 cookie 与存储；宿主把禁止一切网络请求的 CSP 作为文档第一个元素注入，页面不能直接联网，也不能直接调 ACECode 的接口。页面能做的事全部经 `window.acecode.plugin`（宿主在页面脚本之前注入），每个方法返回 Promise：

| 方法 | 作用 |
|---|---|
| `getOptions()` | `{values, hasValue, changed, revision}`：普通选项的值；敏感选项只在 `hasValue` 里说填没填，永远拿不到值 |
| `setOptions(patch)` | 写本插件的选项，与设置页同一个写入口；敏感选项传字符串保存、传 `null` 清除。返回 `{changed, revision}` |
| `onOptionsChanged(callback)` | 选项变了（含自己写的、别处改的）时回调，参数同 `getOptions()`，`changed` 是变了的键；返回取消订阅的函数 |
| `notify(text, level)` | ACECode 弹一句提示，`level` 取 `info` / `ok` / `error` |
| `openExternal(url)` | 在系统浏览器打开 http(s) 地址：来源在 `externalOrigins` 里的直接打开，其它先问用户；返回是否打开了 |
| `invoke(actionId, args)` | 运行本插件的 `command` / `connector` 动作（含 `hidden` 的），`args` 作为程序标准输入里的 `args` 或连接程序 `action` 的参数。`command` 第一次运行同样先由 ACECode 请用户确认；等程序结束（常驻的等到启动）后返回 `{ok, message, data}`，失败时 Promise 拒绝 |
| `close()` | 关闭对话框。页面里按 Esc（页面自己没拦下时）同样关闭 |

关闭后，页面这次改过的选项在设置页高亮一会儿。页面如果跳转到别的网址，ACECode 立即停用它（不再处理它发来的任何调用）。按钮只在本机直连时可用。

`scripts/channel_lab/plugin/ui/settings.html` 是一个完整的例子。

旧版 ACECode 忽略 `settingsActions`。写错的按钮整条不画，原因在兼容性报告的「需要作者修改」里。

### 选项

`userConfig` 的值保存在安装记录里（不在 `config.json`），在 设置 > 集成 > 插件 的插件详情里改，或运行 `acecode plugin set <插件名> <key>=<value>`。

`sensitive: true` 的选项（只能是单个字符串，最长 2048 字节）存进系统凭据库：Windows 是凭据管理器，macOS 是钥匙串；其它系统没有统一可用的凭据库，写在 `<数据目录>/plugins/secrets.json`，文件只有本人可读写。安装记录里只记哪些键有值。设置页的输入框永远是空的，填过时显示「已保存」，可以清除；接口、`acecode plugin show`、TUI 都只说填没填。值照常进钩子、MCP 服务器、消息通道连接程序和设置页按钮程序的环境变量；`${user_config.KEY}` 只在 MCP 配置的 `env` / `headers` 里替换成敏感值。技能和命令正文（会进模型上下文和会话记录）、钩子命令、MCP 的命令与参数、地址（会出现在进程列表和日志里）都不替换敏感选项，程序请从环境变量读。这一点比 Claude Code 严（它也替换进钩子命令和 MCP 参数）。插件新版本把一个选项改成 sensitive 时，安装记录里留着的明文在安装 / 升级时搬进凭据库。卸载时凭据库里的值一起删掉。旧版 ACECode 不保存敏感选项。

选项写入只有一个入口：设置页、命令行、连接程序与设置页按钮程序交还的选项都经它，值没变就什么都不做，变了安装记录的 `options_revision` 加一。daemon 每秒核对一次安装记录，发现变化就推给本机页面，设置页就地更新；正在输入的字段不被覆盖，旁边标「已在别处更新」。

### 暂不支持

- `agents/*.md`（子代理定义）：列出但不加载。
- 插件里的 LSP 配置、输出风格、Claude 的 `channels`。
- 插件市场（`marketplace.json`、从 git 安装）。

这些都会出现在兼容性报告的「已忽略」里。

## 目录与安装记录

| 位置 | 内容 |
|---|---|
| `<数据目录>/plugins/installed.json` | 安装记录：版本、安装目录、启用状态、选项、来源。跨进程加锁读写 |
| `<数据目录>/plugins/cache/<名字>/<版本>-<后缀>/` | 安装副本，只读。每次安装都用新目录，旧目录没人用时删除；删不掉的（Windows 上正在运行）启动时再清理 |
| `<数据目录>/plugins/data/<名字>/` | 插件数据，升级保留；卸载时默认保留，`--purge` 才删 |

插件要保存东西时写 `${CLAUDE_PLUGIN_DATA}`，不要写自己的安装目录。

## 管理

侧栏「插件」和「设置 > 集成 > 插件」共用同一个插件管理界面。右上角「添加」可以上传本地文件夹或 .zip、从 Claude Code 导入，或打开预填了创建请求的新任务。也可以在「官方插件」中直接安装。点击插件可查看详情。

默认显示「你的插件」的前几项，点击「显示全部」可按状态查看完整列表。在设置中选择工作区后，列表按「需要处理 / 本工作区 / 已启用 / 未启用」分组，详情的「设置」页签可调整各层启用状态。

**官方插件图标**在安装前就能显示。主面板和设置里的官方卡片按需向 daemon 取图，未安装时的详情复用同一张图，不下载插件包。旧工坊未提供图片时，卡片可以沿用已安装的官方或预装插件图标。同名的本地插件不会替换官方卡片的图标。

图标只在插件更新后才重新取。目录图标的缓存键是插件包的 SHA-256，包不变图标就不变：daemon 向工坊取一次后存进 `<数据目录>/plugins/catalog-icons/`，之后点刷新、重启、换工作区都读这一份；插件出新版本时 key 跟着变，取新图并删掉旧版本那张。已安装插件的图标版本由图标文件得来。两个图标接口的地址都带着版本，浏览器可以长期存着。取不到的不记住，下次打开再试。

[官方插件市场](https://acecode.cc/workshop/#plugins)的目录为 `https://acecode.cc/workshop/api/plugins`。自建工坊沿用更新源主机，端口加 10000。安装时 daemon 只接受目录里出现过的条目 key（插件包 SHA-256），自己拼下载地址、核对哈希后安装，来源记为 `official`；带 MCP 服务器的插件安装前先确认（MCP 服务器一装上就启动），带钩子的装好后弹信任确认。目录拿不到时主页面显示「无法连接官方插件目录」，已安装的插件照常显示。预装插件从官方目录更新后来源变成 `official`，卸载时同样记为不再自动装回。

**新插件红点**：daemon 启动时查一次官方目录，之后每轮随机隔 3～4 小时再查（失败 30 分钟后重试；桌面版几个工作区的 daemon 共用一份记录，别的 daemon 刚查过就跟着它的时间排，不重复联网）。目录里出现以前没见过、本机也没装的插件，侧栏「插件」、设置「插件」和这个插件在「官方插件」里的图标右上角出现红点。打开插件页即算看过（窗口在后台时等用户切回来看到页面再算），侧栏和设置的红点随即消失；卡片上的红点保留到点开或安装这个插件、或离开插件页为止。第一次拿到目录只建基线、不亮点（刚升级上来不会满屏红点）；拉取失败或目录为空时记录不动；换了工坊地址重新建基线。「有更新」不算新插件，仍由已安装插件行上的「更新」按钮提示。记录在 `<data_dir>/plugins/catalog-news.json`，实现在 [official_plugin_news.cpp](../src/adapters/plugin_install/official_plugin_news.cpp)，前端名单在 `web/src/lib/pluginNewsStore.js`。

| 操作 | 命令行 | 界面 | TUI |
|---|---|---|---|
| 列表 / 详情 | `acecode plugin list` / `show <名字>` | 侧栏「插件」、设置 > 集成 > 插件 | `/plugins`、`/plugins show <名字>` |
| 检查（不安装） | `acecode plugin validate <文件夹或 zip>` | 上传插件 > 检查 | |
| 安装 / 更新 | `acecode plugin add <文件夹或 zip> [--sha256 <值>] [--trust-hooks]` | 插件页 > 添加 > 上传插件（可浏览文件夹或 .zip） | |
| 启用 / 停用 | `acecode plugin enable\|disable <名字> [--scope project\|local]` | 插件行的启用 / 停用、详情右上角开关（设置页选了工作区时写本机层） | `/plugins enable\|disable <名字> [project\|local]` |
| 撤销工作区设置 | `acecode plugin reset <名字> --scope project\|local` | 设置页插件详情 > 设置 > 跟随上一级 | `/plugins reset <名字> project\|local` |
| 改选项 | `acecode plugin set <名字> key=value` | 插件详情 > 设置 | |
| 卸载 | `acecode plugin remove <名字> [--purge]` | 插件行或详情的「⋯ > 卸载」 | |
| 信任钩子 | `acecode plugin trust <名字>` | 安装后的确认、插件详情的「信任钩子」、设置 > 钩子 | |
| 从 Claude Code 迁移 | `acecode plugin import claude [--list] [<id>...]` | 插件页 > 添加 > 从 Claude Code 导入 | |

在会话里让模型安装：内置技能 `plugin-creator` 带两个工具，加载这个技能后才出现在工具表里。`inspect_plugin` 只读检查一个插件文件夹（不收 zip，免得只读工具往数据目录解压）；`install_plugin` 安装文件夹或 zip，要走权限确认，由正在运行的 ACECode 自己执行，装完立即生效（daemon 当场重建钩子注册表与 MCP 运行时，TUI 当场更新 MCP；新钩子反正要先审核）。相对路径按会话目录解析。工具从不信任钩子；无人值守的 goal 回合里装上但停用；定时任务里不开放。技能不让模型在终端里跑 `acecode plugin`：终端找到的 acecode 可能是另一个版本，装进的位置也可能不同。

覆盖安装保留启用状态和选项。不想安装、只试一次：`acecode -p --plugin-dir <文件夹> --enable-skills <插件名>:<技能名> "..."`。

改动何时生效：技能与命令每次读取都看最新的安装记录，立即生效。设置页的操作会让当前 daemon 立即重建钩子注册表和 MCP 运行时，并让消息通道跟上；命令行改动后，正在运行的 ACECode 要重启才会更新钩子和 MCP，消息通道在几秒内自己跟上（每个 daemon 每 5 秒核对一次）。

主题工坊网站的「插件市场」页签与插件页的「官方插件」是同一份目录；网站下载的 zip 也可以用「上传插件」或 `acecode plugin add <zip> --sha256 <值>` 安装。

把自己的插件放进这份目录：在工坊网站的「插件市场」页签点「上传插件」，提交插件 zip（最大 16 MB）。工坊默认上传即公开；工坊管理员开启审核（`Workshop.RequireApproval`）后，上传的插件要审核通过才出现在目录里。更新已公开的插件时要增加版本号。

## 工作区级启用

照 Claude Code 的分层，后面的覆盖前面的：

| 层 | 位置 | 用途 |
|---|---|---|
| 全局 | 安装记录 `installed.json` 的启用状态 | 所有项目的默认 |
| 项目 | `<项目根>/.acecode/settings.json` | 随仓库提交，团队共享 |
| 本机 | `<项目根>/.acecode/settings.local.json` | 只影响自己，应加进 `.gitignore` |

后两个文件里写 `{"enabledPlugins": {"fireworks": false}}`，键也接受 Claude 的 `名字@市场` 写法；文件里其它内容 ACECode 不动。项目根与 `.acecode/mcp.json` 同一规则：从当前目录往上找第一个带 `.acecode/mcp.json` 或 `.git` 的目录，找不到就用当前目录。`.acecode` 正好是数据目录的那一层（在用户目录里开会话）不算工作区。

工作区层只能启停已经安装的插件，不会安装任何东西；设置里写了但本机没装的插件，设置页在选中该工作区时列出来。ACECode 没有「工作区信任」：克隆下来的仓库里的项目设置立即生效，钩子照常逐条审核。

各组件按会话所在目录取分层结果：

- 技能、命令、特效：按会话目录（特效接口带会话 id，由服务端取会话目录；无工作区会话只看全局层）。
- MCP：只在这个工作区启用的插件服务器按项目级服务器接入；全局启用、这个工作区停用的从会话白名单去掉。
- 钩子：执行前按会话目录判断，停用的不执行。daemon 的钩子注册表按 daemon 启动目录建，所以只在别的工作区启用的插件，钩子在这个 daemon 里不出现；桌面版每个工作区一个 daemon，不受影响。
- 进了 worktree 的会话：技能、MCP、特效仍按会话原来的目录；钩子按当前工作目录，也就是 worktree，那里只有提交过的 `settings.json`，没提交的 `settings.local.json` 不在里面。

TUI 和 headless 只服务一个工作区，启动时就按当前目录分层。改动何时生效：经设置页、命令行或 TUI 写入后下次读取即生效；手改文件约 1 秒内被技能、命令、钩子执行与特效看到，已打开会话的 MCP 要新开会话或在设置页操作一次才更新。

还没做：Claude 的托管层（managed）、读取 `.claude/settings.json`、按工作区设置插件选项（选项只有全局一份）。

## 从 Claude Code 迁移

`acecode plugin import claude` 读 `~/.claude/plugins/installed_plugins.json`（或 `CLAUDE_CONFIG_DIR`）。同一插件有多条记录时取用户级、其次最近更新的。导入是复制，之后与 Claude Code 互不影响；ACECode 不会自动读取 Claude Code 已装的插件。

在 Claude Code 里被停用的插件，导入后也是停用。插件页的导入不会信任任何钩子，导入的钩子到 设置 > 钩子 里逐条审核；命令行要一并信任时加 `--trust-hooks`。只提供 LSP 服务器或输出风格的插件（比如 clangd-lsp）没有 ACECode 能加载的组件，导入会失败并说明原因。

打包与安装可以兼容，内容不一定。`validate` 与导入共用一份兼容性报告：

| 分类 | 含义 | 例子 |
|---|---|---|
| 已自动转换 | ACECode 处理后可用 | Claude 写法的说明文件与 `.mcp.json`、`${CLAUDE_PLUGIN_ROOT}` |
| 已忽略 | ACECode 不支持 | `agents/`、`SubagentStop` 等不会触发的钩子事件、`prompt` 型钩子 |
| 需要作者修改 | 不改就不能正常工作 | Windows 上只能在 POSIX shell 里跑的钩子命令、读 `$TOOL_INPUT` 的钩子 |

内置技能 `plugin-creator` 会按这份报告指导生成和迁移插件。

## 代码位置

- 读取（base 层，技能 / 钩子 / MCP 都从这里取已启用插件）：`src/base/plugins/`。进程级快照默认关闭，daemon、TUI、headless 启动时各自开启（`initialize_process_plugins`）。选项的唯一写入口在 `src/base/plugins/plugin_options.cpp`，敏感值的存放在 `src/base/plugins/plugin_secret_store.cpp`（测试用 `ScopedPluginSecretBackend` 换成内存实现，不碰真实凭据库）。
- 设置页按钮：接口 `src/apps/web/routes/routes_plugin_actions.cpp`，程序运行 `src/apps/web/plugin_action_runner.cpp`，选项变更广播 `src/apps/web/plugin_options_watch.cpp`；前端 `web/src/lib/pluginActions.js`。
- 安装、卸载、Claude 导入、预装同步：`src/adapters/plugin_install/`。
- 会话工具：`src/adapters/plugin_install/plugin_install_tool.cpp`；装完后的运行时刷新（设置页接口与工具共用）在 `src/apps/web/plugin_runtime_refresh.cpp`。
- 接入点：`src/domain/skills/skill_registry.cpp`、`src/domain/skills/opencode_command.cpp`、`src/domain/hooks/hook_registry.cpp`、`src/domain/hooks/hook_manager.cpp`、`src/base/config/mcp_config.cpp`；消息通道在 `src/apps/daemon/im_channels.cpp`（收集清单、运行期对账）与 `src/host/channels/core/host.cpp`（平台增删）。
- 命令行 `src/apps/cli/plugins_cli.cpp`，TUI `src/apps/tui/commands/plugins_command.cpp`，HTTP `src/apps/web/routes/routes_plugins.cpp`。
- 前端：`web/src/components/PluginsSettings.jsx`、`web/src/components/PluginEffectsLayer.jsx`、`web/src/lib/plugins.js`、`web/src/lib/pluginEffects.js`。
- 工作区分层：`src/base/plugins/plugin_settings.cpp`，项目根规则 `src/base/utils/project_root.cpp`。
- 测试：`tests/plugins/`、`tests/plugin_install/`、`tests/skills/plugin_skill_integration_test.cpp`、`tests/hooks/plugin_hook_source_test.cpp`、`tests/config/plugin_mcp_config_test.cpp`。
