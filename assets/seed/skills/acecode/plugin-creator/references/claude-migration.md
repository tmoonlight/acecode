# 把 Claude Code 插件改到能在 ACECode 用

`inspect_plugin` 工具会把问题分到 `needs a fix` 和 `ignored` 里。逐条按下面改。

## 钩子需要 POSIX shell（posix_hook）

Claude 插件常把钩子写成 shell 单行命令：

```json
{ "type": "command", "command": "[ -f .x/config.json ] && grep -q ok .x/config.json && echo stale || true" }
```

Windows 上 ACECode 用 `cmd.exe` 运行钩子命令，这类命令会失败。改法：

- 把逻辑挪进脚本，命令只负责调用：`python "${CLAUDE_PLUGIN_ROOT}/hooks/check.py"` 或 `node "${CLAUDE_PLUGIN_ROOT}/hooks/check.mjs"`。
- 确实只能写 shell 时，再加一个 `commandWindows` 字段，给 Windows 单独写一份。

## 钩子读取 $TOOL_INPUT（hook_tool_input_env）

ACECode 不提供 `$TOOL_INPUT` 这类环境变量。事件内容以 JSON 从标准输入传进来：

```python
import json, sys
event = json.load(sys.stdin)
command = event.get("tool_input", {}).get("command", "")
```

字段与 Claude Code 相同：`session_id`、`cwd`、`hook_event_name`、`tool_name`、`tool_input`、`tool_response` 等。

## 钩子判断工具名

钩子输入里的 `tool_name` 是 ACECode 的原生名：`bash`、`file_edit`、`file_write`、`file_read`、`grep`、`glob`。脚本里写 `tool_name == "Bash"` 会判断失败，改成同时接受两种写法。matcher 里的 `Bash`、`Edit`、`Write` 不用改，ACECode 会映射。

## 被忽略的东西（ignored）

| 报告里 | 意思 | 怎么办 |
|---|---|---|
| 子代理定义暂不加载（agents） | `agents/*.md` 现在不会变成可派遣的角色 | 技能正文里「派一个子代理按 agents/x.md 执行」的步骤，改成让当前会话读那份文件后自己执行，或让模型派一个子代理、把文件内容作为任务说明 |
| ACECode 不会触发的钩子事件 | 比如 `SubagentStart`、`SubagentStop`、`Notification` | 挪到 ACECode 支持的事件上，或者删掉 |
| 只运行命令型钩子 | `prompt`、`agent`、`http` 类型的钩子 | 改成 `command` 类型调用脚本 |
| 不支持的字段 | `lspServers`、`outputStyles` 等 | 不影响其它组件；告诉用户这部分不生效 |
| 敏感选项 | `sensitive: true` 的 `userConfig` | 改为让用户通过环境变量提供，或去掉 `sensitive` 并提醒用户值会明文保存 |

## 技能正文里的 Claude 专有写法

- `${CLAUDE_PLUGIN_ROOT}`、`$ARGUMENTS` 不用改，ACECode 会替换。
- 提到 Claude Code 专有工具名（`Task`、`TodoWrite`、`WebFetch`）的地方，改成描述要做的事，让模型自己选 ACECode 的工具。
- 依赖 `node_modules`、Python 依赖的插件，要么把运行时整个放进插件目录，要么在 README 里写清楚需要先安装什么。插件机制不负责安装依赖。

## 改完之后

先用 `inspect_plugin` 检查改好的插件文件夹，没有 `needs a fix` 和 `error` 了再用 `install_plugin` 安装它。

导入过的同名插件会被覆盖安装，选项和启用状态保留。
