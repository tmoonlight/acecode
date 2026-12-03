---
name: plugin-creator
description: 创建、检查和迁移 ACECode 插件。用户要做一个插件，把技能、命令、钩子、MCP 服务器或全屏特效打包给别人一键安装，或者要把 Claude Code / Codex 插件搬到 ACECode、问某个插件能不能用时使用。只想写单个技能时用 skill-creator。
---

# 创建 ACECode 插件

插件是一个文件夹：一份说明文件，加上按约定放置的组件。ACECode 兼容 Claude Code 的插件目录约定，所以写给 ACECode 的插件放进 `.claude-plugin/` 也能被 Claude Code 读到，反过来大多数 Claude Code 插件也能装进 ACECode。

## 先弄清要什么

用一两个问题问清楚，不要一次问一长串：

- 插件要做什么，给谁用。
- 需要哪几种组件。对照下表选，能用一种就不用两种：

| 用户想要 | 组件 | 放在 |
|---|---|---|
| 让模型学会一套做事流程 | 技能 | `skills/<名字>/SKILL.md` |
| 用户输入 `/插件名:命令` 触发一段固定提示 | 命令 | `commands/<名字>.md` |
| 在某个时机自动检查、补上下文或拦截 | 钩子 | `hooks/hooks.json` |
| 让模型调用外部系统 | MCP 服务器 | `.mcp.json` |
| 一轮对话结束时在窗口上播放动画 | 特效（ACECode 独有） | `effects/<名字>.html` |
| 让用户能开关或填写的设置 | 选项 | 说明文件的 `userConfig` |

- 只在 ACECode 用，还是也要给 Claude Code 用。只用特效、或只给 ACECode 用时，说明文件放 `.acecode-plugin/plugin.json`；要兼顾 Claude Code 时放 `.claude-plugin/plugin.json`。特效只在 `.acecode-plugin/plugin.json` 里生效。

## 生成文件

1. 在用户指定的位置建插件文件夹。没指定时问一句，不要默认写进 ACECode 的数据目录。
2. 写说明文件，至少包含 `name`、`version`、`description`。`name` 只能用小写字母、数字和连字符，它同时是技能和命令的前缀。字段细节见 `references/manifest.md`。
3. 写组件：
   - 技能、命令用 Markdown 加 frontmatter，正文里引用插件内文件时写 `${CLAUDE_PLUGIN_ROOT}/相对路径`，ACECode 读取时会替换成绝对路径。
   - 命令参数：`$ARGUMENTS` 是整串参数，`$ARGUMENTS[0]` 与 `$0` 是第一个参数。命令正文里没有占位符时，参数会追加到末尾。
   - 钩子命令写成调用脚本（`python "${CLAUDE_PLUGIN_ROOT}/hooks/check.py"`），脚本从标准输入读事件 JSON。不要写 POSIX shell 单行命令，Windows 上跑不起来。钩子输入里的 `tool_name` 是 ACECode 原生名（`bash`、`file_edit`、`file_write`），matcher 写 `Bash`、`Edit`、`Write` 都能匹配。
   - 特效页面必须是单个 HTML 文件，脚本与样式全部内联。页面放在一个不能联网的隔离框里播放，不能加载任何外部资源，背景保持透明，不要设置 `color-scheme`。
   - 要用户能开关的效果，在 `userConfig` 里声明一个布尔选项，再用特效的 `option` 字段指向它。
4. 插件要保存数据时写进 `${CLAUDE_PLUGIN_DATA}`，不要写进插件自己的目录，升级时那里会被替换。

可以照着内置示例插件「烟花」写：安装后在 ACECode 数据目录的 `plugins/cache/fireworks/` 下，结构说明在它的 `README.md` 里。

## 检查与安装

用本技能带的两个工具，不要在终端里跑 `acecode plugin ...`：终端里找到的 acecode 不一定是正在运行的这一个，装进去的位置和版本都可能对不上。工具表里没有 `inspect_plugin` 和 `install_plugin` 时（较早的 ACECode），请用户在 设置 > 集成 > 插件 里点「添加插件」，选这个插件文件夹。

先检查，再问用户要不要安装。调用 `inspect_plugin` 工具，`path` 填插件文件夹（相对路径按会话目录算）。输出会列出组件、会运行的程序，以及兼容性分类：

- `converted`：ACECode 自动转换后可用，不用改。
- `ignored`：ACECode 不支持，已忽略。告诉用户哪些功能不会生效。
- `needs a fix`：需要改插件。按 `references/claude-migration.md` 修改后重新检查。
- `error`：说明文件有错，必须改。

用户同意后调用 `install_plugin` 工具，`path` 填同一个文件夹，也可以是 `.zip`。装完立即生效，不用重启：技能马上能用，命令可以直接输入 `/插件名:命令`。把输出里列出的命令告诉用户。

插件带钩子时，钩子默认待审核，工具不会替用户信任。请用户到 设置 > 钩子（终端界面用 `/hooks`）看过要运行的命令后自己信任。

改完插件文件后再调用一次 `install_plugin` 覆盖安装，选项和启用状态会保留。

用户在终端里自己操作时，对应的命令是 `acecode plugin validate <文件夹>`、`acecode plugin add <文件夹>`、`acecode plugin trust <插件名>`；不安装就试用可以 `acecode -p --plugin-dir <文件夹> --enable-skills <插件名>:<技能名> "试一下"`。这些只在用户自己的终端里用，命令行装上的插件要重启正在运行的 ACECode 才会更新钩子和 MCP。

## 迁移 Claude Code 插件

1. Claude Code 装过的插件在 `~/.claude/plugins/installed_plugins.json` 里，每条的 `installPath` 是插件目录。用户也可以在侧栏「插件」页右上角点「添加 > 从 Claude Code 导入」，在列表里勾选（较早的版本在 设置 > 集成 > 插件）。
2. 先用 `inspect_plugin` 检查 `installPath`，向用户说明兼容性分类里每一项意味着什么。
3. 用户同意后用 `install_plugin` 安装那个目录。安装是复制，之后与 Claude Code 互不影响。
4. 有 `needs a fix` 时，把插件复制到用户指定的位置，在副本上按 `references/claude-migration.md` 修改，再用 `install_plugin` 装上改好的版本。

不要修改用户 `~/.claude` 下的任何文件。
