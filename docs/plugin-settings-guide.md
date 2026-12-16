# 插件设置页接入指南:按钮、密钥、网页配置页与登录回填

给做 ACECode 插件(尤其是消息通道插件)的开发者。插件详情的「设置」页签以前只有开关和文本框,现在多了四样东西:

- **按钮**:打开网址、交给连接程序做一件事、运行插件里的程序、打开插件自己的网页配置页。不用再拿一个开关冒充按钮。
- **密钥**:`sensitive: true` 的选项存进系统凭据库,不再明文留在安装记录里。
- **网页配置页**:插件自带一个 HTML 页面,在 ACECode 的对话框里打开,经 ACECode 读写选项、运行插件的程序。
- **登录回填**:连接程序或插件程序可以把登录后得到的账号名、令牌交还给 ACECode,账号名这类值改了不必重启连接程序。

规则全文在 [plugins.md](plugins.md)「设置页按钮」「选项」(中文)和 [channel-platform-plugin.md](channel-platform-plugin.md)(英文,消息通道协议)。本文按动手顺序写,示例都能在仓库自带的演示插件 `scripts/channel_lab/plugin/` 里找到原样的版本。

适用版本:master 提交 `14072369`(按钮、密钥、回填)及之后的提交(网页配置页)。首个包含它们的正式版以发版说明为准。旧版 ACECode 的表现见 [第 7 节](#7-兼容旧版-acecode)。

## 1. 把「开关冒充按钮」换成按钮

以前的写法:声明一个布尔选项「打开配置页」,连接程序看到它变成 true 就起本机配置页、打开浏览器。用户想再打开一次得先关再开。

现在在 `.acecode-plugin/plugin.json` 顶层写 `settingsActions`(只认这份说明文件,`.claude-plugin/plugin.json` 里写了不生效):

```json
"settingsActions": [
  { "id": "settings", "title": "配置页", "kind": "page", "page": "ui/settings.html" },
  { "id": "relogin", "title": "重新登录", "kind": "connector", "action": "login" },
  { "id": "check", "title": "测试连接", "kind": "command",
    "command": "bin/tool", "commandWindows": "bin/tool.cmd", "args": ["--check"] }
]
```

| kind | 点了之后 | 适合 |
|---|---|---|
| `url` | 在系统浏览器打开 `url`(只收 http / https) | 打开管理后台、帮助页 |
| `connector` | 把 `action` 交给这个插件**正在运行**的连接程序(消息通道协议里的 `action` 请求) | 重新登录、让连接程序做一件事 |
| `command` | 运行插件里的程序(一次性,或 `resident: true` 常驻) | 测试连接、起本机服务 |
| `page` | 在对话框里打开插件自带的网页配置页 | 填账号、选择、多步设置 |

- `id` 用小写字母、数字、连字符(最长 32),同一插件里不能重复,最多 8 个按钮。`hidden: true` 的不画按钮,只给网页配置页调用。
- `connector` 要求用户已经在 设置 > 集成 > 消息通道 里连上了;`action` 不能叫 `configure` / `configure_options`(传输层保留);没连时 ACECode 提示「消息通道没有连接」。连接程序的回复可以带 `ok`、`message`(提示给用户)、`open_url`(ACECode 在浏览器打开)、`options`(写选项,同第 4 节)。
- 写错的按钮(kind 不认识、程序不在插件里、网址不是 http(s))整条不画,原因出现在插件详情「概览」的兼容性报告「需要作者修改」里,不会悄悄变成别的控件。

**原来的「打开配置页」开关怎么改**:最省事的是改成 `page`(见第 3 节),不用再起本机服务;如果配置页离不开插件自己的本机服务(要联网、要跑插件的库),改成 `command` + `resident: true` 起那个服务,见第 5 节。两种都把布尔选项删掉。

### 1.1 command 动作:程序怎么写

- 程序路径是插件内的相对路径;Windows 上有 `commandWindows` 就用它(无扩展名的脚本在 Windows 上起不来,写 `.cmd` / `.exe`)。
- **第一次点按钮时 ACECode 弹框列出实际命令,用户点「运行」才运行**;插件升级后命令或参数变了会再问一次。这一步在 ACECode 服务端核对,插件绕不过去。
- 工作目录是插件目录;环境变量与钩子、连接程序相同:`ACECODE_PLUGIN_ROOT`、`ACECODE_PLUGIN_DATA`、每个选项的 `ACECODE_PLUGIN_OPTION_<KEY>`(**含敏感选项的值**),另加 `ACECODE_PLUGIN_ACTION`(按钮 id)。
- 标准输入:一行 JSON `{"action": "<按钮 id>", "args": {...}, "run_id": "..."}`,之后关闭。
- 标准输出:每行一个 JSON 事件,其它行(日志)会被忽略;标准错误被丢弃,日志请写 `${ACECODE_PLUGIN_DATA}` 下的文件。

| 事件 | 作用 |
|---|---|
| `{"event":"set_options","options":{"accountName":"张三"}}` | 写本插件的选项(第 4 节) |
| `{"event":"open_url","url":"https://..."}` | 在点按钮的那台电脑的浏览器里打开 |
| `{"event":"notify","text":"正在测试…","level":"info"}` | ACECode 弹一句提示(`level`:`info` / `ok` / `error`) |
| `{"event":"result","ok":true,"message":"连接正常"}` | 结果;有它时以它的 `ok` 为准,否则看退出码 |

- 一次性运行默认 60 秒超时(`timeoutMs` 可设 1 秒到 10 分钟),运行中按钮转圈。
- `resident: true` 不限时,按钮旁边多一个「停止」;再点一次按钮先结束旧的再起新的;插件停用、卸载或 ACECode 退出时结束。

最小的 Python 例子(演示插件里的完整版本见 `scripts/channel_lab/plugin/connector.py` 的 `run_check`):

```python
import json, os, sys

def emit(event):
    sys.stdout.write(json.dumps(event, ensure_ascii=False) + "\n")
    sys.stdout.flush()

request = json.loads(sys.stdin.readline() or "{}")
token = os.environ.get("ACECODE_PLUGIN_OPTION_APPSECRET", "")
emit({"event": "notify", "text": "正在测试连接", "level": "info"})
ok = bool(token)  # 换成真正的测试
emit({"event": "result", "ok": ok, "message": "连接正常" if ok else "缺少应用密钥"})
```

## 2. 密钥放进 sensitive 选项

```json
"userConfig": {
  "appSecret": { "type": "string", "title": "应用密钥", "sensitive": true }
}
```

- 值存进系统凭据库:Windows 是凭据管理器,macOS 是钥匙串。其它系统(Linux、安卓)没有统一可用的凭据库,写在 ACECode 数据目录的 `plugins/secrets.json`,文件只有本人可读写。安装记录 `installed.json` 里只记「这个键有值」。
- 设置页的输入框永远是空的,填过时显示「已保存」,可以清除。接口、`acecode plugin show`、日志、设置页的实时推送都只说填没填。
- **连接程序、钩子、MCP 服务器、按钮程序照常从环境变量 `ACECODE_PLUGIN_OPTION_<KEY>` 读到真实值**,读法不用改。
- `${user_config.appSecret}` 只在 MCP 配置的 `env` / `headers` 里换成真实值。技能和命令正文(会进模型上下文和会话记录)、钩子命令、MCP 的命令与参数(会出现在进程列表和日志里)都不替换,请从环境变量读。
- 敏感选项只能是单个字符串,最长 2048 字节。
- 旧版本的插件把密钥声明成普通字符串、用户已经填过:新版本把它改成 `sensitive: true` 就行,用户升级插件时 ACECode 自动把安装记录里的明文搬进凭据库。
- 卸载插件时凭据库里的值一起删掉。

## 3. 网页配置页(page)

```json
{ "id": "settings", "title": "配置页", "kind": "page", "page": "ui/settings.html",
  "externalOrigins": ["https://sso.example.com"] }
```

页面是插件里的一个 `.html` 文件,在 ACECode 的对话框里打开。先说清楚边界,它决定了页面能做什么:

- **单个文件,最大 1 MiB**:样式、脚本、图片都内联(图片用 `data:` 地址)。
- **不能联网**:页面放在隔离框里,ACECode 禁止它发出任何网络请求(`fetch`、`<img src="https://...">`、把表单提交到某个网址都不行;表单的 submit 事件照常触发,在脚本里处理即可),也拿不到 ACECode 页面的登录状态。要联网的事(测试连接、调登录接口、拉列表)交给插件程序,用 `invoke` 调用(见下)。
- **不能把公司的登录页嵌进来**:登录要在外部浏览器里做,见第 5 节。页面自己跳转到别的网址时,ACECode 会立即停用它。

页面经 ACECode 注入的 `window.acecode.plugin` 做事,每个方法返回 Promise:

| 方法 | 作用 |
|---|---|
| `getOptions()` | `{values, hasValue, changed, revision}`:`values` 是普通选项的值;敏感选项只在 `hasValue` 里说填没填,页面永远拿不到值 |
| `setOptions(patch)` | 写本插件的选项(与设置页同一个入口,同样的校验);敏感选项传字符串保存、`null` 清除。返回 `{changed, revision}`,校验不过时 Promise 拒绝 |
| `onOptionsChanged(callback)` | 选项变了(包括页面自己写的、设置页或连接程序改的)时调用,参数同 `getOptions()`,`changed` 是变了的键。返回取消订阅的函数 |
| `notify(text, level)` | ACECode 弹一句提示 |
| `openExternal(url)` | 在系统浏览器打开 http(s) 地址:来源写在 `externalOrigins` 里的直接打开,其它先问用户。返回是否打开了 |
| `invoke(actionId, args)` | 运行本插件的 `command` / `connector` 按钮(含 `hidden: true` 的),`args` 交给程序标准输入里的 `args` 或连接程序的 `action` 参数。等程序结束(常驻的等到启动)后返回 `{ok, message, data}`(`data` 来自 `result` 事件);失败时 Promise 拒绝。`command` 第一次运行同样由 ACECode 请用户确认 |
| `close()` | 关闭对话框;用户在页面里按 Esc 也会关(页面自己 `preventDefault` 了的除外) |

关闭后,这次在页面里改过的选项会在设置页上高亮一会儿,用户知道改了什么。

一个「填账号 → 测试 → 保存」的骨架(完整版见 `scripts/channel_lab/plugin/ui/settings.html`):

```html
<input id="account"><input id="secret" type="password" placeholder="留空表示不修改">
<button id="test">测试连接</button><button id="save">保存</button>
<script>
  const plugin = window.acecode.plugin;
  plugin.getOptions().then(({ values, hasValue }) => {
    document.getElementById('account').value = values.account || '';
    document.getElementById('secret').placeholder = hasValue.appSecret ? '已保存' : '';
  });
  document.getElementById('test').onclick = async () => {
    try {
      // probe 是一个 hidden 的 command 按钮,真正去连服务器的是插件程序
      const result = await plugin.invoke('probe', { account: document.getElementById('account').value });
      plugin.notify(result.message, 'ok');
    } catch (error) {
      plugin.notify(error.message, 'error');
    }
  };
  document.getElementById('save').onclick = async () => {
    const patch = { account: document.getElementById('account').value };
    const secret = document.getElementById('secret').value;
    if (secret) patch.appSecret = secret;
    await plugin.setOptions(patch);
    plugin.close();
  };
</script>
```

## 4. 登录后把账号回填给 ACECode

连接程序登录成功后,把账号名之类的信息写回插件选项,用户在设置页就能看到。

**第一步:连接程序发 `set_options` 事件**(在标准输出上,和 `status` 事件一样):

```json
{"event": "set_options", "params": {"options": {"accountName": "张三", "accountId": "u-1024"}}}
```

- 只能写本插件 `userConfig` 里声明过的键,校验同设置页;有一个键不对整条忽略(ACECode 日志里有一行原因)。
- 值和已保存的一样时什么都不发生。所以每次连上都回填一遍也没关系。
- 先看 `initialize` 参数 `host_features` 里有没有 `plugin_options`:有才发;旧版 ACECode 没有这一项,会忽略这个事件。

**第二步:在通道清单 `channel-platform.json` 里把这些键列进 `liveOptions`**:

```json
"liveOptions": ["accountName", "accountId"]
```

不写的话,任何选项变化都会让 ACECode 停掉连接程序、用新值重启,回填一次就断开重连一次。列进 `liveOptions` 的选项改了不重启,ACECode 改发 `configure` 请求,参数里多一个 `options`(这些键的当前值);连接程序启动时照常从环境变量读到它们。用户在设置页手改这些值时也走 `configure`。敏感选项写进 `liveOptions` 不生效(改了照样重启,新值从环境变量读)。

`connector` 按钮的回复里带 `options` 也会被写入,规则相同。`initialize` 参数里同样带 `options`:连接程序崩溃后被自动重启时,环境变量还是第一次启动时的,以 `options` 为准。

**别把每次都会变的东西放进选项。** 连接程序回填一个不在 `liveOptions` 里的选项(包括敏感选项)会让自己被重启;如果它是每次登录都换的会话令牌、心跳时间之类,就会重启 → 再回填 → 再重启。这类运行状态写在 `${ACECODE_PLUGIN_DATA}` 下的文件里,选项只放用户需要看到、改动的东西。

## 5. 外部浏览器里登录,结果怎么交回 ACECode

有的登录必须在用户的浏览器里完成(公司单点登录、扫码页面)。ACECode **不提供**让外部网页直接调用的写接口(也就没有给网页的临时令牌):外部网页由插件自己的本机服务承载,登录结果交给插件程序,再由插件程序经标准输出交给 ACECode。这样 ACECode 只信任它自己启动的那个插件进程,不用为浏览器开一道认证口子。

两种做法,按你的插件现在的结构选:

**做法 A:设置页按钮起一个常驻的登录助手(推荐给新写的插件)**

```json
{ "id": "login", "title": "登录", "kind": "command",
  "command": "bin/tool", "commandWindows": "bin/tool.cmd", "args": ["login"], "resident": true }
```

1. 程序起一个只监听 `127.0.0.1`、随机端口的本机网页服务。
2. 输出 `{"event":"open_url","url":"http://127.0.0.1:<端口>/"}`,ACECode 在用户的浏览器里打开这个页面;需要跳到公司登录页时,回调地址指向这个本机服务。
3. 浏览器里完成登录,本机服务拿到账号与令牌,程序输出:
   ```json
   {"event":"set_options","options":{"accountName":"张三","appSecret":"<令牌>"}}
   {"event":"result","ok":true,"message":"已登录"}
   ```
   然后退出(或继续常驻,等下一次)。令牌放在 `sensitive` 选项里,直接存进凭据库。
4. 设置页就地更新;连接程序在运行时,非 `liveOptions` 的值(比如令牌)变了会被重启并读到新值。

用户点「停止」或再点一次按钮会结束这个助手;ACECode 退出时也会结束它。

**做法 B:由正在运行的连接程序起本机服务(现有插件改动最小)**

如果连接程序已经会起本机配置页:

1. 清单里加一个 `connector` 按钮,比如 `{ "id": "setup", "title": "配置页", "kind": "connector", "action": "open_setup" }`,删掉原来冒充按钮的开关。
2. 连接程序收到 `action` 请求 `open_setup` 时起服务,回复 `{"ok": true, "open_url": "http://127.0.0.1:<端口>/"}`,ACECode 在浏览器里打开。
3. 浏览器里登录完成后,连接程序发 `set_options` 事件(第 4 节);回填的账号名列进 `liveOptions`,连接不会断。

做法 B 要求用户先连上消息通道;第一次配置(还没有账号、连不上)时请用做法 A 或网页配置页。

## 6. 需求对照

| 需求 | 现在怎么做 |
|---|---|
| 设置页按钮,kind 为 page / url / command,不支持时给诊断 | `settingsActions` 顶层字段,四种 kind(多一个 `connector`)。没有做成 `userConfig` 的 `type: "action"`:旧版 ACECode 会把不认识的 type 当成文本框并保存值。写错的按钮进兼容性报告 |
| 插件配置页容器 + 最小 bridge,不给页面 token | `page` 动作 + `window.acecode.plugin`。在要求的六个方法之外加了 `invoke`:页面不能联网,测试连接、登录这类事必须经插件程序 |
| 统一变更入口 + `plugin_options_changed` 广播,编辑中不覆盖 | 所有写选项的路(设置页、命令行、连接程序、按钮程序、网页配置页)走同一个入口;ACECode 每秒核对安装记录并推送,正在输入的字段不被覆盖,旁边标「已在别处更新」 |
| `sensitive: true` 加密落盘、只回掩码 + hasValue、日志脱敏 | 存系统凭据库(Linux / 安卓是只有本人可读写的文件,不是加密),接口只回 `hasValue`,日志与推送不含值 |
| 外部浏览器页面的受控回写(短期令牌) | 换了做法:不给浏览器开写接口,由插件程序经标准输出交回(第 5 节) |
| 配置完成的收尾反馈 | 关闭网页配置页后高亮这次改过的选项 |
| 插件自定义说明 / 按钮区 | 按钮区即 `settingsActions`;自定义说明区不做(设置页不默认加说明文字),长说明放进你的网页配置页 |

## 7. 兼容旧版 ACECode

| 新写法 | 旧版 ACECode 的表现 | 建议 |
|---|---|---|
| `settingsActions` | 忽略,设置页没有按钮 | 继续提供原来的斜杠命令或说明 |
| `sensitive: true` | 不保存这个选项 | 连接程序在环境变量为空时退回读自己的配置文件 |
| `liveOptions` | 忽略,回填会重启连接程序 | 回填前先比较,值没变就不发 |
| `set_options` 事件 | 忽略 | 看 `host_features` 有没有 `plugin_options`,没有就不发 |
| `configure` 的 `options` | 没有这个字段 | 按「可能没有」处理 |

## 8. 自测

用演示插件对照着跑一遍:

```
python scripts/channel_lab/lab.py --acecode <acecode 可执行文件>
```

打开它打印的 ACECode 地址,插件 > channel-lab > 设置:「配置页」是网页配置页,「打开演示 IM」「重新连接」是 `connector` 按钮,「检查演示 IM」是 `command` 按钮;连上演示 IM 后「账号」由连接程序回填(清单里列在 `liveOptions`,不会重启);「演示口令」是敏感选项。改完自己的插件后同样检查:

- 第一次点 `command` 按钮会弹确认,列出的命令就是你写的;
- 敏感选项填过后,在 ACECode 数据目录、日志里搜那串值,搜不到;
- 连接程序回填账号名后,ACECode 日志里没有 `restarted with a new manifest`。
