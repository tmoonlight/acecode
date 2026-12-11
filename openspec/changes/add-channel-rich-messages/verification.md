# 验证记录(2026-12-11)

## 自动测试

- `acecode_unit_tests` 全量 7667 个通过;消息通道相关 194 个通过(ChannelCards、RichOutbound、RichRouter、
  PluginTransportTest、PluginCapabilitiesParse、PluginManifest、RemoteControlHub、ChannelOutbound、ChannelRouter、
  ImChannelPluginEndToEnd、ImChannelsEndToEnd 等)。
- `ImChannelPluginEndToEnd.RichPluginStreamsAndApprovesThroughCards`:生产装配 + 真实 SessionRegistry + 脚本化模型 +
  真实插件子进程,插件按下权限卡片的「允许」后工具执行,卡片收到 closed,回复以草稿 + 带 stream_id 的定稿到达。
- `web/src/lib/channelsSettings.test.js`;`python -m unittest discover -s scripts/channel_lab -p "test_*.py"`(20 个,1 个
  POSIX 启动脚本用例在 Windows 跳过)。
- 静态闸门 check_layers / check_ownership / check_file_size / check_doc_paths / validate_map 通过。

## 真实 daemon + 演示 IM(Windows,隔离用户目录,真实模型)

`lab.py --acecode build/proxy-auth-tests/acecode.exe`,无头浏览器驱动演示 IM 页面:

- 「演示 IM」卡片显示清单里的说明;`acecode plugin set` 改 displayName / cardDescription 后卡片与 IM 标题跟着变,
  连接程序重启后自动连回。
- `/help` 菜单卡片、输入 `/` 弹出命令列表(来自 set_commands,27 条)、`/model` 选择卡片(当前模型有标记)、
  `/status` 状态卡片、`/sessions` 列表卡片。
- 约 300 字的回复:草稿区在生成过程中逐步变长(20 次采样,4 → 313 字),写完换成定稿。
- 需要确认的 file_write:权限卡片 → 点「允许」→ 工具执行 → 卡片显示「已允许」→ 回复到达。
- AskUserQuestion:提问卡片(两个选项 + 其他答案 + 取消提问)→ 点第一个选项 → 卡片显示「已回答」→ 回复到达。
- `--plain-text`:连接程序不声明能力,页面收到的是以前的纯文字。
- 页面无脚本错误;真实 `~/.acecode/config.json` 与 `plugins/installed.json` 未改动。

## 没有验证

- 内网 / 客户 IM 的真实接入;macOS / Linux 上的演示启动脚本;`send_file` 的图片在真实回合里的显示。
- 回合以 task_complete 收尾且只有总结时,IM 会在回复之后再收到一条总结文字:这是以前就有的行为,本次没有改。
