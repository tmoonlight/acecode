# 插件说明文件字段

## 查找顺序

ACECode 按这个顺序找说明文件，找到第一份就停，不合并：

1. `.acecode-plugin/plugin.json`
2. `.claude-plugin/plugin.json`
3. `.codex-plugin/plugin.json`
4. 根目录 `plugin.json`（必须带 `"$schema": "https://agent-plugins.org/schemas/1.0.0/plugin.schema.json"`）

都没有时，只要有 `skills/`、`commands/`、`agents/`、`hooks/hooks.json` 或 `.mcp.json`，也当作插件，名字取文件夹名。

## 通用字段（与 Claude Code 相同）

| 字段 | 说明 |
|---|---|
| `name` | 必填。小写字母、数字、连字符，字母开头，最长 64。`btw`、`side`、`turn`、`acecode`、`inline` 是保留名 |
| `version` | 版本号，建议填写 |
| `description` | 一句话说明 |
| `author` | 字符串或 `{"name": "..."}` |
| `homepage` / `repository` / `license` / `keywords` | 元数据 |
| `skills` / `commands` / `agents` | 在约定目录之外追加的路径，字符串或数组，必须在插件目录内 |
| `hooks` | 追加的钩子文件路径，或直接写 `{"事件名": [...]}` |
| `mcpServers` | 追加的 MCP 配置文件路径，或直接写服务器表 |
| `userConfig` | 选项，见下 |

ACECode 不支持、会忽略的字段：`lspServers`、`outputStyles`、`channels`、`apps`、`dependencies`。

## userConfig

```json
"userConfig": {
  "region": {
    "type": "string",
    "title": "地区",
    "description": "调用哪个地区的服务",
    "default": "cn"
  },
  "celebrate": {
    "type": "boolean",
    "title": "每轮结束放烟花",
    "description": "开启后，每轮对话结束时播放特效",
    "default": false
  }
}
```

- `type`：`string`、`number`、`boolean`、`directory`、`file`。
- 可选：`default`、`required`、`min` / `max`（数字）、`multiple`（字符串列表）。
- `sensitive: true` 的选项 ACECode 暂不支持，不会保存。
- 值的引用方式：
  - 文本里写 `${user_config.region}`，技能、命令正文与钩子命令、MCP 配置里都会替换。
  - 钩子进程的环境变量 `ACECODE_PLUGIN_OPTION_REGION` 与 `CLAUDE_PLUGIN_OPTION_REGION`。

用户在 设置 > 集成 > 插件 的插件详情里改，或运行 `acecode plugin set <插件名> region=us`。

## effects（ACECode 独有，只在 `.acecode-plugin/plugin.json` 里生效）

```json
"effects": [
  {
    "name": "fireworks",
    "page": "./effects/fireworks.html",
    "on": "Stop",
    "durationMs": 4500,
    "option": "celebrate"
  }
]
```

| 字段 | 说明 |
|---|---|
| `name` | 小写字母、数字、连字符 |
| `page` | 插件内的 `.html` 文件 |
| `on` | 目前只支持 `Stop`：用户自己发起的一轮对话结束时 |
| `durationMs` | 播放时长，500 到 15000 毫秒，默认 4000 |
| `option` | 由哪个布尔选项控制；不写就是每次都播放 |

页面放在盖满窗口、点击穿透、只允许脚本的隔离框里，禁止一切网络请求。

## 变量

| 变量 | 值 |
|---|---|
| `${CLAUDE_PLUGIN_ROOT}` / `${ACECODE_PLUGIN_ROOT}` | 插件安装目录（只读，升级时会换） |
| `${CLAUDE_PLUGIN_DATA}` / `${ACECODE_PLUGIN_DATA}` | 插件数据目录（升级、卸载都保留） |
| `${CLAUDE_SKILL_DIR}` | 当前技能目录（只在技能正文里） |
| `${user_config.KEY}` | 选项值 |

路径一律是正斜杠的绝对路径。钩子进程还能拿到同名的环境变量，以及 `CLAUDE_PROJECT_DIR`（会话目录）。

## MCP 服务器

`.mcp.json` 两种写法都接受：

```json
{ "mcpServers": { "db": { "command": "node", "args": ["${CLAUDE_PLUGIN_ROOT}/server.js"] } } }
```

```json
{ "web": { "type": "http", "url": "https://example.com/mcp", "headers": { "Authorization": "Bearer ..." } } }
```

服务器在 ACECode 里的名字是「插件名:服务器名」。用户自己配置了同名服务器时，用户的优先。
