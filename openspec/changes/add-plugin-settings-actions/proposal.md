## Why

插件设置页只会画开关和文本框。接入方要在设置页放一个「打开配置页 / 登录」的按钮,只能借一个布尔选项:
勾上让连接程序起本机配置页,想再打开一次得先关再开。敏感选项(`sensitive: true`)不保存,密钥只好写成
普通字符串,明文留在 `installed.json`。插件自己的配置页登录后回填选项,会让连接程序重启;
设置页开着时别处改了选项,页面也不会跟着变。

## What Changes

- 说明文件新增 ACECode 专有字段 `settingsActions`(只在 `.acecode-plugin/plugin.json` 生效),
  设置页画成按钮。四类动作:`url`(外部浏览器打开)、`connector`(交给正在运行的消息通道连接程序)、
  `command`(运行插件里的程序,一次性或常驻)、`page`(插件自带的网页配置页,放进隔离框)。
  写错的动作不画、在兼容性报告里写明原因,不静默降级成文本框。
- `command` 动作沿用钩子的规矩:第一次运行前列出实际命令请用户确认,定义变了重新确认,服务端核对。
  程序在标准输出逐行交回事件:写选项、打开网址、提示、结果。
- `sensitive: true` 的选项存进系统凭据库(Windows 凭据管理器、macOS 钥匙串;其余平台退回数据目录里
  只有本人可读的文件),安装记录只记哪些键有值;接口、命令行与报告只回「是否已填」;值照常进子进程
  环境变量与 MCP 配置的 env / headers,不替换进技能与命令正文(会进模型上下文)、钩子命令和 MCP 参数。已有明文在安装或升级时搬走。
- 选项真正变化时安装记录的 `options_revision` 加一;daemon 每秒核对安装记录,有变化就向本机页面推
  `plugin_options_changed`(设置页、命令行、另一个 daemon、连接程序交还的改动都经这一处)。
  设置页就地更新,正在输入的字段不被覆盖。
- 消息通道清单新增 `liveOptions`:列出的选项改了不重启连接程序,改由 `configure` 的 `options` 告诉它。
  连接程序可以发 `set_options` 事件交还选项(`host_features` 带 `plugin_options` 时可用)。
- 插件网页配置页:daemon 以纯文本返回页面,前端放进只允许脚本、禁一切网络的隔离框,注入宿主转交接口
  `getOptions / setOptions / onOptionsChanged / notify / openExternal / close / invoke`,
  不给页面任何 token;关闭后高亮刚改过的选项。
- 需求单里的「外部浏览器页面凭短期 token 回写」不做:外部页由插件自己的本机服务承载,
  结果经插件程序的标准输出(`command` 常驻动作或连接程序的 `set_options`)交还。
  插件自定义说明区不做(与 UI 文案约束冲突),说明放进插件自己的页面。

## Impact

`src/base/plugins/`(说明文件、安装记录、选项、凭据库、报告)、`src/base/platform/process/`(子进程退出码)、
`src/adapters/plugin_install/`、`src/adapters/im/plugin/`、`src/host/channels/core/`、
`src/apps/daemon/im_channels.cpp`、`src/apps/web/`(插件路由、动作运行、选项广播)、`src/apps/cli/plugins_cli.cpp`、
前端插件详情页。旧版 ACECode 忽略 `settingsActions` 与 `liveOptions`,`sensitive` 选项仍不保存。
