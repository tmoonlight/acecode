# 本机 IM 通道实验室

一个只在本机运行的「演示 IM」,加上把它接进 ACECode 的消息通道插件。用它看清楚[消息通道插件协议](../../docs/channel-platform-plugin.md)里每种帧到了 IM 里是什么样:流式回复、卡片和按钮、命令补全、图片,以及关掉这些能力后的纯文本兜底。

只用 Python 3.8+ 标准库;页面不引用任何外部资源,只监听 `127.0.0.1`。

要写自己的消息通道插件,或者把已有的连接程序升级到流式、卡片和图片消息,看[消息通道插件接入指南](../../docs/channel-plugin-guide.md)。

| 文件 | 作用 |
| --- | --- |
| `lab.py` | 启动器:运行演示 IM,可选再起一个隔离的 ACECode |
| `server.py` | 演示 IM 服务:网页、历史(SQLite)、浏览器的 SSE 推送、给连接程序的接口 |
| `web/` | 演示 IM 的页面 |
| `plugin/` | 可安装的 ACECode 插件:`channel-platform.json` 清单 + 连接程序 `connector.py` |
| `test_lab.py` | 自动测试:扮演 ACECode 驱动真实的连接程序和服务 |

## 运行

### 接进你平常用的 ACECode

```
python scripts/channel_lab/lab.py
acecode plugin add scripts/channel_lab/plugin
```

然后在 ACECode 的 设置 > 集成 > 消息通道 里连接「演示 IM」,打开 <http://127.0.0.1:39123/> 给自己发消息。端口被占用时会换一个,以 `lab.py` 打印的地址为准。

### 起一个隔离的 ACECode 一起跑

```
python scripts/channel_lab/lab.py --acecode <acecode 可执行文件> [--open] [--plain-text] [--image-limit-kb 50] [--web-dir <网页构建目录>]
```

它会:

1. 在运行目录下建一个私有用户目录 `profile/`(Windows 上改 `USERPROFILE` / `APPDATA` / `LOCALAPPDATA`,其它系统改 `HOME`);
2. 从你的 `~/.acecode/config.json` 只复制模型相关的设置(`saved_models`、`default_model_name` 和它们用到的几项、网络代理),不带 MCP、技能、通道和 `web.static_dir`;
3. 把插件装进这个用户目录,启动 daemon,等它就绪后打开「演示 IM」通道;
4. 打印演示 IM 和这个 ACECode 的网页地址;`--open` 在浏览器里打开演示 IM。

`--plain-text` 让连接程序不声明富消息能力,看 ACECode 的纯文本兜底。

`--image-limit-kb` 调小图片消息的上限(ACECode 设置 `channel_images.max_base64_bytes`,默认 300 KB),看图片自动减色、降分辨率;`--web-dir` 让隔离的 ACECode 用你自己 `pnpm build` 出来的网页(改了前端或图片渲染页时用,不必重编 acecode)。两项只对这次启动有效。

停止:Ctrl+C,或另开终端运行 `python scripts/channel_lab/lab.py --stop`。它只停自己启动的进程,不改你的配置。

运行目录默认是系统临时目录下的 `acecode-channel-lab`,`--runtime-dir` 可以换;`--stop` 要带同一个目录。

| 运行目录里 | 内容 |
| --- | --- |
| `chat-v2.sqlite3`、`files/` | 聊天历史和收到的文件,重启后还在 |
| `server.json` | 服务地址和给连接程序的口令 |
| `profile/` | 隔离用户目录;复制过去的模型设置含密钥,不要分享 |
| `daemon.log` | 隔离 ACECode 的输出 |

连接程序的日志在插件数据目录的 `connector.log`(隔离时是 `profile/.acecode/plugins/data/channel-lab/`)。

## 插件选项

| 选项 | 作用 |
| --- | --- |
| 显示名称 `displayName` | 卡片标题(清单的 `labelOption`),也是演示 IM 页面的标题 |
| 卡片简介 `cardDescription` | 卡片上的一句说明(清单的 `descriptionOption`);留空用清单里的 `description` |
| 纯文本模式 `plainText` | 不声明 `text_stream`、`cards`、`commands` |
| 运行目录 `runtimeDir` | 去哪里找演示 IM 的 `server.json`;留空用默认目录 |

在插件详情的「设置」里改,或者 `acecode plugin set channel-lab "displayName=实验 IM"`。改完连接程序会重启,卡片马上换名字,不用重启 ACECode。

## ACECode 的帧在浏览器里变成什么

| ACECode 发来 | 页面上 |
| --- | --- |
| `stream_delta` | 回复逐段打出来;`seq` 接不上或 `offset` 对不上就停在那里,等最终文本 |
| `send_text` 带 `stream_id` | 用全文替换同一条草稿 |
| `send_text` 不带 `stream_id` | 一条普通回复 |
| `stream_discard` | 草稿消失 |
| `send_card` | 按 `type` 画卡片;不认识的类型显示 `fallback_text` |
| `send_card`(`image`) | 一条图片消息,下面标出「图 N · 宽×高 · 大小」,点开看大图;对应回复正文里的「[图 N]」。AI 在工具里看过的图(截图、`show_image`)标题是「已查看图像」,生成的图是「已生成图像」,旁边标出工具名 |
| `update_card` | 卡片按钮变灰,显示 `text`(例如「已允许」) |
| `set_commands` | 输入 `/` 时弹出命令列表 |
| `send_file` | 文件给下载链接(图片附件走 `image` 卡片;纯文本模式下图片直接显示) |
| `set_typing` | 顶栏显示「正在输入」 |

浏览器发回去的:

- 打字发送 → `inbound`,私聊,`chat` = `sender` = `me`,`reply_context` 带演示 IM 里的消息号。回复还没写完时发的文字会直接插进正在进行的回合(和 Web 里回复中按 Enter 一样),不用等它结束。
- 卡片上 `command` 按钮 → `inbound` 的 `text` 是按钮的 `command`,并带 `card_action`。`fill` 按钮只把文字放进输入框。
- 多选题勾选后「提交」、填写其他答案 → `answer.prefix` + 值(多个值用 `answer.separator` 连接),同样带 `card_action`。
- 命令列表里:Enter 或点击直接发送,Tab 只补全到输入框;需要参数的命令(`fill`)只放进输入框。

演示 IM 同一时间只接一个连接程序。`initialize` 的 `reason` 是 `auto` 时,连接程序不抢别人正在用的连接,卡片显示需要登录,点「登录」(`action login`)后才接管。

## 写连接程序要注意的

- 标准输出只写协议行。`connector.py` 一开始就把 `print` 改到标准错误,免得误打的字让 ACECode 判定协议错误并重启进程。
- 标准错误被 ACECode 丢弃,日志写到 `ACECODE_PLUGIN_DATA` 下的文件。
- 先回复 `initialize`,再去做连接这类慢事,进度用 `status` 报告(请求 30 秒超时)。
- UTF-8,每行写完立即 flush。Windows 上 Python 的文本标准输出按系统代码页编码,中文会变成非 UTF-8 字节,所以直接写 `sys.stdout.buffer`。
- 标准输入读到 EOF 就退出,daemon 崩溃时不会留下孤儿进程。
- Windows 的 `.cmd` 必须一直在前台等 Python 结束,并且自己不往标准输出写任何东西(`@echo off`)。
- 不要把 ACECode 自己发出的消息当成 `inbound` 报回去。这里只有浏览器里用户发的消息才会进 `inbound`。
- 判断一条消息是不是卡片,看消息类型字段(这里是演示 IM 的 `kind`),不要在文字里找 `"acecode": "card/1"`:模型的回复可以包含任何文字。
- 选项从 `ACECODE_PLUGIN_OPTION_<KEY>` 读,KEY 是选项名转大写、非字母数字换成下划线(`displayName` → `DISPLAYNAME`)。
- POSIX 启动脚本 `plugin/bin/connector` 需要可执行权限(`chmod +x`)。

## 按钮细节

与协议文档一致,集中在 `web/app.js` 开头的 `GUESS`:

- 单选卡片用 `question_single`，多选卡片用 `question_multi`。旧主机发送 `question` 时按 `multi_select` 区分。题号 `index` 从 1 开始。
- 多选提交和自己填写的答案也带 `card_action`,`action_id` 用 `submit` / `custom`;ACECode 判断按钮是否过期只看 `card_id`。
- `menu` 的条目和 `choice` 的选项没有 `id`,按下时 `action_id` 分别用条目的 `name` 和选项的序号。

## 测试

```
python -m unittest discover -s scripts/channel_lab -p "test_*.py" -v
```

测试用临时目录和随机端口起真实的 `server.py`,像 ACECode 那样启动 `connector.py`(Windows 上另测一次经 `cmd.exe` 启动 `bin\connector.cmd`),在它的标准输入输出上收发协议帧。
