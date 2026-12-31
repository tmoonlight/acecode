# 消息通道插件接入指南

给要把自己的 IM 接进 ACECode 的开发者:怎么把演示程序跑起来,以及按最新协议写(或改进)一个消息通道插件。协议的权威说明是 [channel-platform-plugin.md](channel-platform-plugin.md)(英文),本文是按动手顺序写的中文版,字段以那份文档和 ACECode 实际发出的数据为准;文中的 JSON 示例都取自 ACECode 真实发出的消息,只截短了长文本。

插件设置页上的按钮、密钥(敏感选项)、网页配置页,以及登录后把账号回填给 ACECode,见 [plugin-settings-guide.md](plugin-settings-guide.md)。

适用版本:ACECode 1.0.48 及以后(流式回复、卡片、图片消息、回合中插话都在这一版)。更早的版本只有纯文本,见 [第 11 节](#11-兼容旧版-acecode)。

## 1. 整体是怎么连起来的

```
你的 IM 服务器  ⇄  连接程序(你写的,打包成 ACECode 插件)  ⇄  ACECode(daemon)
                    ↑ ACECode 把它当常驻子进程启动
                    ↑ 双方通过标准输入 / 标准输出,一行一个 JSON 对话
```

- **连接程序**:一个普通的可执行程序或脚本,任何语言都行。它负责登录 IM、收发 IM 消息、把 IM 里的东西画出来;ACECode 只通过下面的协议和它说话,不知道 IM 的细节。
- **插件**:装连接程序的包。装进 ACECode 后,设置 > 集成 > 消息通道 里会多出一张卡片,用户点「连接」就启动连接程序。
- **用户怎么用**:在 IM 里给自己发消息(`account: self`),消息进到 ACECode 的一个会话里,AI 的回复、确认请求、提问、图片再从连接程序发回 IM。

## 2. 先把演示程序跑起来

仓库里的 `scripts/channel_lab/` 是一套完整可运行的例子:一个在浏览器里打开的「演示 IM」,加上把它接进 ACECode 的插件。写自己的连接程序之前,建议先跑一遍,看清楚每种消息到了 IM 里应该是什么样子。

### 2.1 准备

- Python 3.8 或更新版本(只用标准库,不用装任何包)。
- 一个 ACECode:安装版里的 `acecode` 程序,或自己编出来的 `build/.../acecode.exe`。
- 你平常用的 ACECode 里至少配好一个模型(隔离运行时会把模型设置复制过去)。

### 2.2 方式一:隔离运行(推荐先用这个)

```
python scripts/channel_lab/lab.py --acecode <acecode 程序的路径> --open
```

它会:

1. 启动演示 IM 服务(默认 http://127.0.0.1:39123/,端口被占用时自动换);
2. 在运行目录下建一个私有用户目录 `profile/`,从你的 `~/.acecode/config.json` **只复制模型相关的设置**(不带 MCP、技能、通道、网页目录),所以不会碰你平常的数据;
3. 把演示插件装进这个私有用户目录,启动一个隔离的 ACECode daemon,等它就绪后自动连接「演示 IM」通道;
4. 打印两个地址:演示 IM 和这个 ACECode 的网页。`--open` 会顺手在浏览器里打开演示 IM。

看到 `「演示 IM」通道已连上。` 就可以在演示 IM 里给自己发消息了。

### 2.3 方式二:接进你平常用的 ACECode

```
python scripts/channel_lab/lab.py
acecode plugin add scripts/channel_lab/plugin
```

然后在 ACECode 的 设置 > 集成 > 消息通道 里连接「演示 IM」,打开 http://127.0.0.1:39123/ 发消息。

### 2.4 启动参数

| 参数 | 作用 |
| --- | --- |
| `--acecode <路径>` | 另外启动一个隔离的 ACECode(方式一) |
| `--open` | 在浏览器里打开演示 IM |
| `--plain-text` | 连接程序不声明任何富消息能力,看 ACECode 的纯文本兜底(旧插件收到的就是这样) |
| `--port <端口>` | 演示 IM 的端口,默认 39123 |
| `--runtime-dir <目录>` | 运行目录,默认系统临时目录下的 `acecode-channel-lab`;`--stop` 要带同一个目录 |
| `--image-limit-kb <数字>` | 把图片消息的上限调小(默认 300 KB),看图片被自动减色、降分辨率 |
| `--web-dir <目录>` | 让隔离的 ACECode 用你自己 `pnpm build` 出来的网页。改了前端、或者用的 acecode 是旧网页时才需要;安装版不用 |
| `--stop` | 停止这个运行目录里的演示 IM 和它启动的 ACECode |

停止:在启动它的终端按 Ctrl+C,或者另开终端运行 `python scripts/channel_lab/lab.py --stop`。它只停自己启动的进程,不改你的配置。

### 2.5 运行目录里有什么

| 文件 | 内容 |
| --- | --- |
| `chat-v2.sqlite3`、`files/` | 演示 IM 的聊天历史和收到的文件,重启后还在 |
| `server.json` | 演示 IM 的地址和给连接程序用的口令 |
| `profile/` | 隔离的用户目录;复制过去的模型设置含密钥,不要发给别人 |
| `profile/.acecode/logs/daemon_<日期>.log` | 隔离 ACECode 的日志,消息通道相关的行带 `[channels]` |
| `daemon.log` | 隔离 ACECode 的控制台输出 |

连接程序自己的日志在插件数据目录的 `connector.log`(隔离运行时是 `profile/.acecode/plugins/data/channel-lab/`)。

### 2.6 在演示里试一遍

| 在演示 IM 里发 | 应该看到 |
| --- | --- |
| 「写 300 字介绍长城」 | 回复一段段打出来(流式),写完后变成完整的一条 |
| `/help` 或输入 `/` | 命令菜单卡片;输入 `/` 时弹出命令补全 |
| `/model`、`/status`、`/sessions` | 选择卡片、状态卡片、带「切换」按钮的列表卡片 |
| 「在当前目录新建 a.txt 写入 hello」(会话不是「完全访问权限」时) | 权限确认卡片,点「允许」后卡片变灰并显示「已允许」 |
| 「用 AskUserQuestion 问我一个选择题」 | 提问卡片,点选项即回答 |
| 「先写一句介绍，用 visual 画三个方框加箭头，最后写一句总结」 | 依次收到介绍、图片、总结 |
| 「用 mermaid 画一个流程图」 | 同上,图是 mermaid 画的 |
| 让 AI 用 `show_image` 看一张会话目录里的图 | 先来一条标题「已查看图像」、带工具名的图片消息,再是回答 |
| AI 还在回复时再发一句「最后加一行:完毕」 | 这句直接插进正在进行的回合,AI 在同一轮里照做 |

### 2.7 演示的文件分工

| 文件 | 作用 |
| --- | --- |
| `lab.py` | 启动器:起演示 IM,可选再起一个隔离的 ACECode |
| `server.py` | 演示 IM 服务:网页、聊天历史(SQLite)、推给浏览器的事件流、给连接程序的接口 |
| `web/` | 演示 IM 的网页;`app.js` 里每种卡片怎么画可以直接参考 |
| `plugin/` | 可安装的 ACECode 插件:清单、启动脚本和连接程序 `connector.py` |
| `test_lab.py` | 自动测试:扮演 ACECode 驱动真实的连接程序,可以照着写你自己的测试 |

`plugin/connector.py` 只有 500 多行,是这份指南里所有规则的参考实现。

## 3. 插件包怎么组织

```
your-im/
├── .acecode-plugin/
│   └── plugin.json            插件说明:名字、版本、给用户填的选项
├── channel-platform.json      消息通道清单:告诉 ACECode 怎么启动连接程序
├── bin/
│   ├── connector              Linux / macOS 启动脚本(要有可执行权限)
│   └── connector.cmd          Windows 启动脚本
└── connector.py               连接程序本体(语言随意)
```

### 3.1 plugin.json

```json
{
  "name": "your-im",
  "version": "1.0.0",
  "description": "一句话说明",
  "userConfig": {
    "displayName":     {"type": "string",  "title": "显示名称", "default": "我的 IM"},
    "cardDescription": {"type": "string",  "title": "卡片简介", "default": ""},
    "server":          {"type": "string",  "title": "服务器地址", "default": ""}
  }
}
```

`userConfig` 里的每一项会出现在插件详情的「设置」里,用户可以改;也可以用命令 `acecode plugin set your-im server=https://...`。连接程序从环境变量读这些值(见 3.4)。

### 3.2 channel-platform.json

```json
{
  "schema": "acecode.channel-platform.v1",
  "name": "your-im",
  "label": "我的 IM",
  "description": "在我的 IM 里给自己发消息即可使用 ACECode。",
  "labelOption": "displayName",
  "descriptionOption": "cardDescription",
  "command": "bin/connector",
  "commandWindows": "bin/connector.cmd",
  "account": "self"
}
```

| 字段 | 说明 |
| --- | --- |
| `schema` | 固定写 `acecode.channel-platform.v1` |
| `name` | 小写字母开头,只含小写字母、数字、`-`,2–32 个字符;不能和内置平台重名。会用作数据目录名和地址里的平台名,**发布后不要改** |
| `label` | 卡片标题,1–64 字节 |
| `description` | 可选,卡片上的一句说明,最多 300 字节 |
| `labelOption` / `descriptionOption` | 可选,指向 `userConfig` 里的选项名。用户在插件设置里填了,卡片就用填的名字 / 简介;清空就回到 `label` / `description`。改完马上生效,不用重启 ACECode |
| `command` | 启动的程序,相对清单所在目录或绝对路径,文件必须存在 |
| `commandWindows` | 可选,Windows 上用它代替 `command`(没有扩展名的脚本在 Windows 上起不来) |
| `args` | 可选,参数列表,最多 32 个;`${manifest_dir}` 会换成清单目录的绝对路径 |
| `account` | 只能是 `self`:插件登录的是用户自己的账号 |
| `features` | 可选,`["watched_groups"]` 打开群聊代答 |

**卡片名字要用 `labelOption` 改**,不要拿 `status` 事件里的 `display_name` 去改:`display_name` 是用户本人在 IM 里的名字,群聊代答时 ACECode 靠它告诉 AI 它代表的是谁。

### 3.3 启动脚本

- Windows 的 `.cmd` 必须**一直在前台等连接程序结束**,并把退出码带回去;自己不能往标准输出写任何东西(第一行 `@echo off`)。不要用会「另起进程再结束自己」的方式启动,在 ACECode 看来那就是程序崩了。
- Linux / macOS 的脚本用 `exec` 把自己替换成真正的程序,并记得 `chmod +x`。
- 找不到运行环境(比如没装 Python)时,写一行 `{"event":"status","params":{"state":"failed","detail":"找不到 Python 3,请先安装"}}` 再退出,卡片会显示这句话。

`plugin/bin/connector.cmd` 和 `plugin/bin/connector` 可以直接照抄。

### 3.4 连接程序能拿到的环境变量

| 变量 | 内容 |
| --- | --- |
| `ACECODE_PLUGIN_ROOT` | 插件目录。**每次更新插件都会被整个替换**,不要往里写东西 |
| `ACECODE_PLUGIN_DATA` | 插件的数据目录,登录状态、缓存、日志都放这里 |
| `ACECODE_PLUGIN_NAME` | 插件名 |
| `ACECODE_PLUGIN_OPTION_<KEY>` | 每个 `userConfig` 选项一个。KEY 是选项名转大写、非字母数字换成下划线,例如 `displayName` → `ACECODE_PLUGIN_OPTION_DISPLAYNAME` |

连接程序的工作目录是清单所在目录;它的标准错误会被 ACECode 丢掉,日志请自己写到 `ACECODE_PLUGIN_DATA` 下。

### 3.5 安装与更新

```
acecode plugin add <插件文件夹或 zip>      安装或更新
acecode plugin set <插件名> key=value      改选项
acecode plugin list / show <插件名>        查看
acecode plugin remove <插件名>             卸载
```

也可以在 ACECode 的 插件 页面「上传插件」。装好后不用重启,消息通道的卡片当场出现;改了清单或选项,ACECode 会重启连接程序。

## 4. 协议基础

### 4.1 帧格式

UTF-8,**一行一个 JSON 对象,每行最多 1 MiB**(双向都是)。四种帧:

| 方向 | 帧 | 例子 |
| --- | --- | --- |
| ACECode → 插件 | 请求(要回复) | `{"id": 1, "method": "send_text", "params": {...}}` |
| 插件 → ACECode | 回复 | `{"id": 1, "ok": true, "result": {...}}` 或 `{"id": 1, "ok": false, "error": "原因"}` |
| ACECode → 插件 | 通知(不回复) | `{"method": "stream_delta", "params": {...}}` |
| 插件 → ACECode | 事件 | `{"event": "inbound", "params": {...}}` |

规矩:

- 标准输出**只写协议行**,每写一行立刻 flush。往标准输出打了一行不是 JSON 对象的东西,ACECode 会认为协议出错并重启连接程序。Python 里最稳的做法是一开始就把 `sys.stdout` 换成标准错误,协议行直接写 `sys.stdout.buffer`(Windows 上 Python 的文本输出按系统代码页编码,中文会乱)。
- 收到不认识的**通知**直接忽略(ACECode 可能比你的程序新);收到不认识的**请求**回 `ok: false`。
- 标准输入读到结尾(EOF)就退出,ACECode 崩了也不会留下孤儿进程。
- 一条通知处理出错不能拖垮整个进程。

### 4.2 主循环骨架

照 `plugin/connector.py` 的 `main()` 简化:

```python
out = sys.stdout.buffer
sys.stdout = sys.stderr                  # 误打的 print 不会污染协议

def send(frame):
    out.write((json.dumps(frame, ensure_ascii=False) + "\n").encode("utf-8"))
    out.flush()

for line in sys.stdin.buffer:            # 读到 EOF 循环结束,程序退出
    frame = json.loads(line)
    method, params = frame.get("method"), frame.get("params") or {}
    if "id" not in frame:                # 通知:不回复
        handle_notification(method, params)
        continue
    try:
        send({"id": frame["id"], "ok": True, "result": handle_request(method, params)})
    except Exception as e:
        send({"id": frame["id"], "ok": False, "error": str(e)})
    if method == "initialize":
        start_im_connection()            # 先回复,再去做慢事
    elif method == "shutdown":
        break
```

发事件(`status`、`inbound`)可以在别的线程里,但写标准输出要加锁,保证一行不会被另一行插进来。

### 4.3 initialize:第一件事

ACECode 发来:

```json
{"id": 1, "method": "initialize", "params": {
  "protocol_version": 1, "platform": "your-im", "reason": "user",
  "settings": {"watched_groups": []},
  "host_features": ["text_stream", "cards", "card_actions", "commands", "image_cards", "split_question_cards", "session_id_tag"]}}
```

你回复(**30 秒内**,连接 IM、装依赖这类慢事放到回复之后,进度用 `status` 报告):

```json
{"id": 1, "ok": true, "result": {"protocol_version": 1, "capabilities": {
  "max_text_units": 65536,
  "supports_typing": true,
  "max_upload_bytes": 26214400,
  "text_stream": true,
  "stream_interval_ms": 300,
  "cards": ["notice", "permission", "question", "question_single", "question_multi", "next_step", "menu", "list", "choice", "status", "image"],
  "commands": true,
  "max_image_base64_bytes": 524288}}}
```

| 能力 | 含义 |
| --- | --- |
| `max_text_units` | 一条文字的长度上限(64–65536,默认 4000)。ACECode 会按图片位置分段，单段超出 IM 长度限制时请插件自行拆分 |
| `count_utf16` | 长度按 UTF-16 单位计 |
| `batch_turn_output` | 把一个回合的多段输出合成一条发(声明了 `text_stream` 时不起作用) |
| `supports_typing` | 支持「正在输入」,会收到 `set_typing` |
| `max_upload_bytes` / `max_download_bytes` | 能发 / 能收的文件大小上限 |
| `text_stream` | 要流式回复(打字机效果),见第 6 节 |
| `stream_interval_ms` | 两段草稿之间最短间隔,100–5000,默认 300 |
| `cards` | 插件支持的卡片类型列表。填 `true` 启用全部常规卡片，提问沿用 `question`。未支持的卡片改发文字。见第 7、8 节 |
| `commands` | 要命令表(用来做 `/` 补全),每次 `initialize` 成功后收到一条 `set_commands`,之后表变了再收一条 |
| `max_image_base64_bytes` | 你的 IM 一条图片消息能收多大(按 base64 后的长度算)。ACECode 取它和自己的设置(默认 300 KB)中较小的,最多 960 KB |
| `session_id_tag` | 要会话 id。属于某个会话的每条 `send_text`,正文末尾空一行后带 `<session_id>会话id</session_id>`(流式只有定稿带,草稿、卡片、文件不带)。标签是纯文本,有些 Markdown 渲染器会把不认识的标签藏掉,要显示、去掉还是换个样子由插件处理 |

`reason`:`user` 是用户刚点了「连接」;`auto` 是 ACECode 启动时自动恢复、或连接程序崩溃后重启。如果账号同时只能在一处登录,`auto` 时不要去抢别人正在用的连接,改报 `login_required`(见 4.4)。

`protocol_version` 只能是 1。富消息全是在版本 1 上加字段,所以要靠 `host_features` 判断对面的 ACECode 会不会发这些东西(见第 11 节)。

### 4.4 status:报告连接状态

```json
{"event": "status", "params": {
  "state": "connected", "detail": "", "retry_stopped": false,
  "account": "me", "display_name": "张三",
  "extra": {"login_required": false}}}
```

- `state`:`connecting` / `connected` / `retrying` / `failed` / `stopped`。`detail` 是给用户看的一句话。
- `account` 必须在第一条 `inbound` 之前报上来,否则收到的消息会被丢掉。
- 需要用户重新登录(比如账号在别处被顶掉)时报 `extra.login_required: true`:卡片显示「需要登录」和「登录」按钮,ACECode 不再自动重试;用户点「登录」时你会收到 `action` 请求 `{"name": "login"}`,开始登录后立即回复,结果再用 `status` 报。
- 状态没变就不用重复发。

### 4.5 inbound:把用户的消息交给 ACECode

```json
{"event": "inbound", "params": {
  "address": {"kind": "private", "chat": "me", "sender": "me"},
  "message_id": "唯一编号",
  "text": "帮我看看这段代码",
  "mentioned": false, "from_self": false,
  "sender_name": "我", "chat_name": "",
  "timestamp_ms": 1765500000000,
  "quote_text": "",
  "attachments": [],
  "reply_context": {"message_id": 23}}}
```

- 私聊时 `chat` 必须等于 `sender`;`account: self` 时只有 `sender` 是账号本人的私聊消息才会进会话。
- 编号只能用字母、数字和 `- _ . : @ + / = $`,最长 128 字节。
- `reply_context` 是你自己的数据(比如 IM 里的消息号),ACECode 原样带回给这条消息的回复,方便你做「引用回复」。
- **不要把 ACECode 发出去的消息当成 inbound 报回来**,否则会自己跟自己对话。分清「用户发的」和「ACECode 发的」是连接程序的责任。
- 用户点了卡片上的按钮,也是发一条 inbound,见 7.4。
- 用户发图片或文件:放进 `attachments`(`{kind, name, mime_type, size, remote_ref}`),ACECode 会再用 `download` 请求让你把内容写到指定路径。

### 4.6 ACECode 会发给你的请求和通知

| 方法 | 类型 | 参数 | 要回复的 | 超时 |
| --- | --- | --- | --- | --- |
| `initialize` | 请求 | 见 4.3 | `protocol_version`、`capabilities` | 30 秒 |
| `configure` | 请求 | `settings` | `{}` | 10 秒 |
| `send_text` | 请求 | `address`、`text`(Markdown)、`reply_context`、可选 `stream_id` | `outcome`:`sent` / `held` / `failed`,失败时带 `error` | 60 秒 |
| `send_card` | 请求 | `address`、`card`、`reply_context` | 同上 | 60 秒 |
| `update_card` | 请求 | `address`、`card_id`、`type`、`state`、`text` | 同上 | 60 秒 |
| `send_file` | 请求 | `address`、`path`、`name`、`mime_type`、`reply_context` | 同上 | 120 秒 |
| `download` | 请求 | `attachment`、`dest` | `ok`、`error` | 120 秒 |
| `action` | 请求 | `name`、`args` | 任意对象 | 120 秒 |
| `shutdown` | 请求 | `{}` | `{}`,然后退出 | 3 秒 |
| `stream_delta` | 通知 | `address`、`stream_id`、`seq`、`offset`、`text`、`reply_context` | 不回复 | — |
| `stream_discard` | 通知 | `address`、`stream_id`、`reason` | 不回复 | — |
| `set_commands` | 通知 | `commands` | 不回复 | — |
| `set_typing` | 通知 | `address`、`on` | 不回复 | — |

超时的请求按失败处理,**不会重发**(ACECode 不知道它到底送没送到)。

## 5. 结构化消息:怎么区分收到的东西

ACECode 发来的每样东西,靠**帧的方法名和卡片的 `type`** 区分,不需要也不允许从文字里猜:

| 收到 | 是什么 | IM 里建议的样子 |
| --- | --- | --- |
| `stream_delta` | AI 回复的草稿片段 | 一条正在「打字」的消息,不断往后追加 |
| `send_text` 带 `stream_id` | 草稿对应文字的定稿 | 用这段文字替换同一条草稿 |
| `send_text` 不带 `stream_id` | 图片之后的文字、未流式发送的回复，或纯文本模式下的提示 | 普通文字消息 |
| `stream_discard` | 草稿作废 | 删掉那条草稿 |
| `send_card` | 非回复内容:确认请求、提问、命令结果、提示、图片…… | 按 `card.type` 画成卡片或图片消息(第 7、8 节) |
| `update_card` | 之前某张卡片的状态变了 | 按钮变灰,旁边显示 `text`(如「已允许」) |
| `set_commands` | 命令表 | 输入 `/` 时的补全列表 |
| `send_file` | 文件(或没有图片卡片能力时的图片) | 文件消息 |
| `set_typing` | 会话忙 / 闲 | 「正在输入」提示 |

声明了 `cards` 之后,`send_text` 只用来发 AI 的回复正文,其它东西一律走卡片。这样 IM 就知道哪些消息该做打字机效果、哪些该画成可点的元素。

**判断一条 IM 消息是不是卡片,要看你自己 IM 里的消息类型字段**(在你的 IM 协议里给卡片单独一种消息类型),不要去文字里找 `"acecode": "card/1"`:AI 的回复可以包含任何文字,包括一张卡片的抄本。

## 6. 流式回复(打字机效果)

声明 `text_stream: true` 后,AI 的每段回复这样到达:

1. 若干条 `stream_delta`:

   ```json
   {"method": "stream_delta", "params": {"address": {...}, "stream_id": "s_e4vPZIdZFpwN",
    "seq": 3, "offset": 42, "text": "接下来的几个字", "reply_context": {"message_id": 80}}}
   ```

   - `stream_id`:每段回复一个新的(AI 在两次工具调用之间写的一段话算一段回复)。
   - `seq`:从 1 开始,每条加 1。
   - `offset`:这条片段之前草稿已有的**字符数(按 Unicode 码点算,和 Python 的 `len()` 一致)**。
   - 通知不保证送达(你处理不过来时 ACECode 会把排队的片段合并)。**发现 `seq` 跳号或 `offset` 对不上,就停止追加,等定稿**。
2. 一条带同一个 `stream_id` 的 `send_text`:这是定稿,用它的全文替换草稿。**只有定稿算数**,草稿可以随便显示。
3. 或者一条 `stream_discard`:草稿作废,删掉它。`reason` 是 `corrupted`(这段回复坏了、正在重新生成)、`replaced`(对话记录被改写,或这段只是中间步骤、只发最后一条回复)或 `ended`(回合停止或出错)。

默认每轮只发最后一条回复(机主可以用 `/verbose on` 改成每一步都发)。这时一步写够 200 字才开始推草稿,第一片带上前面的全部文字、`offset` 为 0;更短的回复直接以不带 `stream_id` 的 `send_text` 发来。

支持图片时，草稿只显示首图之前的文字。回复以图开头时，已有的可见草稿会收到 `stream_discard`，原因为 `replaced`。图后的文字会单独发来，见第 8.1 节。

思考过程和工具进度不会流式发送;后台会话、群聊代答也不流式。

## 7. 卡片

### 7.1 每张卡片都有的字段

```json
{"acecode": "card/1", "type": "permission", "id": "c_x9F2kq0LmB3a",
 "title": "需要你确认一个操作:bash", "body": "```\n{\"command\":\"rm -rf build\"}\n```",
 "fallback_text": "需要你确认一个操作:bash\n…\n回复 /approve 7 允许(仅这一次),或 /deny 7 拒绝。",
 "actions": [...]}
```

| 字段 | 说明 |
| --- | --- |
| `acecode` | 固定 `card/1` |
| `type` | 卡片类型 |
| `id` | 随机编号,每张卡片不同。按钮回传、`update_card` 都靠它找卡片 |
| `fallback_text` | 没有卡片能力时 ACECode 会发的那段文字。画不出来的卡片就显示它,通知预览也可以用它 |
| `title`、`body` | 可选;`body` 是 Markdown |
| `actions` | 可选,按钮列表 |

### 7.2 按钮

按钮是 `{id, label, style, command}` 或 `{id, label, style, fill}`:

- `command`:**按下就把这段文字当作用户的消息发回去**,同时带上 `card_action`(见 7.4)。
- `fill`:把文字放进输入框,让用户补全后自己发(用于要带参数的命令,如 `/resume `)。
- `style`:`primary`(推荐项)、`danger`(危险操作)或没有。

### 7.3 各类卡片

| `type` | 额外字段 | 按钮 |
| --- | --- | --- |
| `notice` | `level`(`info` / `error`),可选 `page` | 长文字分页时有「上一页 / 下一页」 |
| `permission` | `request_id`、`tool`;`body` 是参数 | 「允许」(只这一次)/「拒绝」 |
| `question` | `request_id`、`index`(从 1 开始)、`total`、`header`、`options`、`multi_select`、`allow_custom`、`answer`、可选 `expires_at_ms` | 根据 `multi_select` 选择下方交互。三种提问卡片都能取消、填写答案，第 2 题起可返回上一题 |
| `question_single` | 同 `question`，`multi_select: false` | 单选，每个选项一个按钮，点击即发送，如 `/aq 1` |
| `question_multi` | 同 `question`，`multi_select: true` | 多选，勾选后一次提交，如 `/aq 1,3` |
| `next_step` | `ask` | 一到两个;第一个是推荐项,按下就把它的文字作为回答 |
| `menu` | `groups`、可选 `note` | 在条目里 |
| `list` | `items` 每页最多 100 条，编号跨页连续。多页时有 `page` | 每项的按钮(切换会话、使用技能)、上一页 / 下一页 |
| `choice` | `options` | 在选项里 |
| `status` | `fields` | 无 |
| `image` | 见第 8 节 | 无 |

在 `capabilities.cards` 数组中声明 `"question_single"` 和 `"question_multi"`，即可按 `card.type` 分别渲染 AskUserQuestion 的每一题。主机在 `host_features` 中用 `split_question_cards` 标明支持。建议同时保留 `"question"` 兼容旧主机。某个题型未单独声明时，主机优先发通用 `question`，也不支持通用卡片时才发文字。切题和关闭时，`update_card` 的 `type` 与原卡片一致。

几个真实样本(长文字截短):

**提问**(多选或自己填写时,把 `answer.prefix` 加上用 `answer.separator` 连起来的选项值,或 `answer.prefix` 加上用户写的字,作为消息发回,同样带 `card_action`):

```json
{"acecode": "card/1", "type": "question_single", "id": "c_qiQYcTFlYSyS", "index": 1,
 "header": "随便问问", "body": "如果能立刻学会一项技能,你最想学会什么?",
 "multi_select": false, "allow_custom": true, "answer": {"prefix": "/aq ", "separator": ","},
 "options": [{"value": "1", "label": "一门新语言", "description": "能和更多地方的人交流"}, ...],
 "actions": [{"id": "option-1", "label": "一门新语言", "style": "primary", "command": "/aq 1"}, ...,
             {"id": "cancel", "label": "取消提问", "command": "/aq --cancel"}],
 "fallback_text": "需要你确认(第 1/1 题)【随便问问】…"}
```

**状态**:

```json
{"acecode": "card/1", "type": "status", "id": "c_e9YrxrRFwvuP", "title": "当前会话",
 "fields": [{"label": "平台", "value": "演示 IM"}, {"label": "模型", "value": "ACEModel-starrylight"},
            {"label": "状态", "value": "空闲"}],
 "fallback_text": "平台:演示 IM\n…"}
```

**选择**(`current: true` 是当前项):

```json
{"acecode": "card/1", "type": "choice", "id": "c_N2ZGmSPlNdj7",
 "options": [{"label": "glm-5.2", "command": "/m glm-5.2"},
             {"label": "ACEModel-aurora", "command": "/m ACEModel-aurora", "current": true}],
 "fallback_text": "可用模型(* 为当前):…"}
```

**列表**:

```json
{"acecode": "card/1", "type": "list", "id": "c_tHMY_DNk-gZK", "page": {"current": 2, "total": 2},
 "items": [{"index": 11, "title": "/skill-creator", "subtitle": "Create or update …",
            "actions": [{"id": "use", "label": "使用", "fill": "/skill-creator "}]}],
 "actions": [{"id": "prev", "label": "上一页", "command": "/more 1"}],
 "fallback_text": "可用技能(发送 /技能名 [要求] 使用):…"}
```

**菜单**(`/help`):

```json
{"acecode": "card/1", "type": "menu", "id": "…", "title": "可用命令",
 "groups": [{"title": "会话", "items": [
   {"name": "/status", "short": "/st", "args": "", "description": "当前会话、模型和待处理事项", "command": "/status"}]}],
 "fallback_text": "可用命令(括号内是简写):…"}
```

### 7.4 按钮按下后发回什么

```json
{"event": "inbound", "params": {
  "address": {"kind": "private", "chat": "me", "sender": "me"},
  "message_id": "…", "text": "/approve 7",
  "card_action": {"card_id": "c_x9F2kq0LmB3a", "action_id": "approve"}, ...}}
```

- `text` 就是按钮的 `command`。
- `card_action` 说明是哪张卡片的哪个按钮。菜单条目和选择项没有 `id`,`action_id` 填什么都行(ACECode 只核对卡片)。
- ACECode 会核对这张卡片是否还有效:已经处理过的确认请求、不是当前这道的提问、下一条消息之后的「下一步」按钮、被新列表取代的列表、已经离开的会话里的卡片,按下都只回一句提示、不执行。所以你**不必**自己判断按钮是否过期,只要如实带上 `card_action`。
- 不带 `card_action` 的消息,ACECode 当作用户手打的文字处理。

### 7.5 update_card

```json
{"id": 9, "method": "update_card", "params": {"address": {...},
 "card_id": "c_x9F2kq0LmB3a", "type": "permission", "state": "closed", "text": "已允许"}}
```

`state` 是 `closed`(已处理,`text` 说明怎么处理的,比如「已允许」「已回答」)或 `expired`(被新卡片取代、或用户已经往下说了)。把卡片的按钮变灰,可以在旁边显示 `text`。**就算你不画状态变化,也必须回复这个请求**(回 `outcome: sent`)。

## 8. 图片消息

声明的 `cards` 里有 `image` 时,下面三种图都会作为**单独的一条图片消息**(`send_card`,`type: image`)发过来,图本身是 base64 编码的 PNG 或 JPEG,直接解码显示即可:

### 8.1 AI 在回复里画的图

ACECode 把回复里的顶层 ```` ```visual ```` 或 ```` ```mermaid ```` 代码块画成图片，按原文顺序发送。假设一条回复里先有介绍，再有图，最后有总结，插件会依次收到 `send_text`、`send_card`、`send_text`，三条的 `reply_context` 相同。总结会等图片或它的兜底文字发出后再到达。

1.0.48 版先发带「[图 1]」等标记的全文，再追加图片。两种顺序都可以直接按收到的帧展示，无需解析正文。图片卡片字段保持不变。

```json
{"acecode": "card/1", "type": "image", "id": "c_lw66k7HFV603",
 "kind": "visual", "index": 1, "stream_id": "s_fIkMTsRecj8A",
 "mime_type": "image/png", "width": 1370, "height": 171, "bytes": 21743,
 "name": "figure-1.png", "data": "iVBORw0KGgo…",
 "fallback_text": "[可视化图表] 请在 ACECode 桌面版或网页中查看"}
```

- `index` 是图在这段回复里的序号，从 1 开始。可选的 `stream_id` 标识所属的流式回复。
- 整条回复只有图时,不发文字,只发图片消息(草稿会被作废)。
- 图画不出来(没有浏览器、脚本出错或超时、压不到上限等)时,不发图片消息,改发 `fallback_text` 这段文字。

### 8.2 AI 看过的图

AI 用工具看了图片时(浏览器截图、桌面截图、`show_image` 打开的图、MCP 工具返回的图,也就是 ACECode 网页上显示「已查看 N 张图像」的那些),工具一结束,每张图各发一条,排在 AI 接下来的回答之前:

```json
{"acecode": "card/1", "type": "image", "id": "c_IqOsrmh21FwR",
 "kind": "viewed", "title": "已查看图像",
 "tool": "show_image", "tool_call_id": "call_Brb3qDsLuS2snFa3vh1bT1rs",
 "mime_type": "image/png", "width": 1462, "height": 559, "bytes": 45996,
 "name": "chart.png", "data": "iVBORw0KGgo…",
 "fallback_text": "已查看图像:chart.png"}
```

`image_generate` 生成的图 `kind` 是 `generated`、`title` 是「已生成图像」。`tool` 是工具的原生名字(`browser_screenshot`、`show_image`、桌面的 `computer_*`、MCP 工具名……),IM 可以拿它显示一个小标签,让用户知道 AI 看了什么。

### 8.3 kind 一览

| `kind` | 来源 | 额外字段 |
| --- | --- | --- |
| `visual` | 回复里的 visual 代码块画成的图 | `index`、`stream_id` |
| `mermaid` | 回复里的 mermaid 代码块画成的图 | `index`、`stream_id` |
| `viewed` | 工具结果里 AI 看过的图 | `title`(已查看图像)、`tool`、`tool_call_id` |
| `generated` | `image_generate` 生成的图 | `title`(已生成图像)、`tool`、`tool_call_id` |
| `attachment` | AI 回复里附带的图片 | — |

所有图片消息都有 `mime_type`(`image/png` 或 `image/jpeg`)、`width`、`height`、`bytes`(解码后的字节数)、`name`、`data`。

### 8.4 大小

- 图片按 base64 后的长度限制:取 ACECode 设置 `channel_images.max_base64_bytes`(默认 300 KB)和你声明的 `max_image_base64_bytes` 中较小的,最多 960 KB(整条消息要放进 1 MiB 的一行)。
- 超过时 ACECode 会自动缩小:先减少颜色(256 色、64 色),再换 JPEG,再降分辨率,最小降到长边 480 像素;还放不下就不发图片,改发文字(AI 看过的图则退回 `send_file` 发文件)。
- 你的 IM 对单张图片有更严格的限制,就在 `max_image_base64_bytes` 里声明,ACECode 会替你压好。

没声明 `image` 的插件:回复里的 visual 图只剩一行占位文字、mermaid 图保留源码;AI 看过的图走 `send_file` 发文件。

## 9. 命令表

声明 `commands: true` 后,每次 `initialize` 成功都会收到下面这条;用户在 ACECode 里装卸、启停插件后,几秒内会再收到一条,用新表整份换掉旧表:

```json
{"method": "set_commands", "params": {"commands": [
  {"name": "/status", "short": "/st", "args": "", "description": "当前会话、模型和待处理事项",
   "group": "会话", "command": "/status"},
  {"name": "/resume", "short": "/r", "args": "<编号|会话 ID>", "description": "切换会话",
   "group": "会话", "fill": "/resume "},
  {"name": "/plan-review:review", "short": "", "args": "", "description": "对一个方案逐题做设计审查",
   "group": "插件", "fill": "/plan-review:review "}]}}
```

用它做输入框里的 `/` 补全:有 `command` 的选中即发送,有 `fill` 的只放进输入框让用户补参数。这张表和 `/help` 的内容是同一份,最后是「插件」一组:ACECode 里全局启用的插件带来的指令,`short` 为空,一律用 `fill`。一个连接程序只有一张表,所以某个工作区单独启停的插件不反映在这里;用户发 `/help` 看到的才是当前会话实际能用的。

## 10. AI 回复时用户又发消息

不用做任何特殊处理,照常发 `inbound` 即可。会话正在跑时,用户发来的普通文字(不以 `/` 开头、不带附件)会直接插进正在进行的回合,和 ACECode 网页里回复中按 Enter 一样:AI 在当前工具调用或这段回复写完后就会读到,并在同一回合回答。那一刻这条消息才出现在 ACECode 的会话记录里。内置命令(`/status`、`/stop`、`/approve` 等)任何时候都立即执行;技能命令(`/技能名`)和带附件的消息仍然等回合结束再处理。回合在 AI 读到之前出错或被停止时,这条消息会丢,需要重发。

## 11. 兼容旧版 ACECode

- 富消息是在协议版本 1 上加的字段,旧版 ACECode 不发 `host_features`,也不会发 `stream_delta`、`send_card` 这些。**`host_features` 缺失时按纯文本工作**:所有内容都从 `send_text` / `send_file` 来。
- 只看到 `host_features` 里没有 `image_cards` 时,说明这个 ACECode 不会发图片消息。
- 你声明了某种能力而对面的 ACECode 不认识,它会忽略;你不声明,ACECode 就按纯文本发给你。两边谁新谁旧都能工作。
- 收到不认识的卡片 `type`(以后可能会加),显示它的 `fallback_text`。

## 12. 改进现有连接程序的清单

从纯文本版本升级时,逐条对照:

1. `initialize` 收到就回复,登录、连 IM 放到回复之后,进度用 `status` 报。
2. 按需要在 `capabilities` 里声明 `text_stream`、`cards`(要画图片就带上 `image`)、`commands`,以及 `max_image_base64_bytes`(IM 对图片有限制时)。
3. 读 `host_features`,缺失时退回纯文本逻辑。
4. 按帧的方法名和卡片 `type` 分发(第 5 节的表),在你的 IM 协议里给卡片和图片单独的消息类型,**不要在文字里找标记**。
5. 流式:按 `stream_id` 维护草稿,`seq` / `offset` 对不上就停止追加;定稿替换草稿;`stream_discard` 删草稿。
6. 卡片按钮:`command` 按下即发,`fill` 只放进输入框;发回的 `inbound` 带 `card_action`。
7. `update_card`:按钮变灰并显示 `text`;**一定要回复**。
8. 图片消息:解码 `data` 显示;`kind` 为 `visual` / `mermaid` 时可以在图上标「图 N」,`viewed` / `generated` 时显示 `title` 和 `tool`。
9. 卡片名字和简介用清单的 `labelOption` / `descriptionOption` 交给用户改,**不要用 `status.display_name`**(那是用户本人的名字)。
10. 绝不把 ACECode 发出的消息当 `inbound` 报回来。
11. 标准输出只写协议行并立刻 flush;日志写到 `ACECODE_PLUGIN_DATA`;标准输入 EOF 就退出。
12. Windows 的 `.cmd` 一直在前台等程序结束。

## 13. 调试

| 想知道 | 看哪里 |
| --- | --- |
| 连接程序收到 / 发出了什么 | 你自己的日志(建议把每个请求的方法名和结果写下来) |
| ACECode 这边发生了什么 | `<数据目录>/logs/daemon_<日期>.log`(默认数据目录是用户目录下的 `.acecode`),搜 `[channels]` |
| 清单为什么没出现卡片 | 日志里的 `[channels] plugin manifest skipped: …`,后面就是原因 |
| 图为什么没发成图片 | 日志里的 `figure N (...) not rendered: …` 或 `image attachment … sent as a file: …` |
| 连接状态 | 设置 > 集成 > 消息通道 里的卡片;日志里的 `[channels/<平台名>] state …` |

自测时可以不经过 ACECode:直接启动你的连接程序,在它的标准输入里一行一行粘贴 JSON(先粘一条 `initialize`),看标准输出回了什么。`scripts/channel_lab/test_lab.py` 里的 `FakeAce` 就是这么做的,写自动测试可以照着它:设好 `ACECODE_PLUGIN_*` 环境变量、启动子进程、收发 JSON 行。

常见问题:

| 现象 | 原因 |
| --- | --- |
| 卡片一直「重试中」,日志说协议错误 | 标准输出里混进了不是 JSON 的东西(调试打印、启动脚本的回显) |
| 卡片显示「连接中」后超时 | `initialize` 没在 30 秒内回复(在回复前做了慢事) |
| 发了消息 ACECode 没反应 | 还没报 `status` 里的 `account`;或者私聊的 `chat` 和 `sender` 不一致;或者 `sender` 不是账号本人 |
| AI 自己跟自己聊起来 | 把 ACECode 发出的消息当 `inbound` 报回来了 |
| 卡片按钮按了没用,回一句「已失效」 | 卡片确实过期了(见 7.4),这是正常行为 |
| 图片消息收不到,只收到文件 | `cards` 里没声明 `image` |
| Windows 上一连接就「已退出」 | `.cmd` 没有在前台等程序,或者把内容写到了标准输出 |
