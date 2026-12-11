## Why

插件消息通道只有纯文字:模型回复要等整段写完才发,权限确认、提问、斜杠命令的回复都拼成一段文字。
接入自家 IM 的插件想做打字机效果和可点的卡片,但收到的内容没有任何可以区分的结构。
另外插件通道卡片的名字写死在清单里、说明写死在前端,用户在插件选项里改「显示名称」不起作用。

## What Changes

- 清单新增 `description`、`labelOption`、`descriptionOption`:卡片说明可写在清单里,
  名字和说明可交给插件选项;默认与以前相同。
- 插件协议在版本 1 上做加法(版本号写死,不能升):`initialize` 多 `host_features`,
  插件按需声明 `text_stream` / `stream_interval_ms` / `cards` / `commands`。
- 流式:`stream_delta` / `stream_discard` 单向通知,定稿仍是带 `stream_id` 的 `send_text`。
- 卡片:`send_card` / `update_card`;每张卡片带 `acecode: "card/1"`、类型、随机 id 与兜底文字。
  权限请求、提问、「下一步」、提示与命令回复(/help、/sessions、@ref、/skills、/model、/mode、
  /effort、/status、分页)做成卡片;`set_commands` 交出命令表。
- 入站 `card_action`:按钮按下即发它预填的命令,宿主核对卡片是否仍有效,失效只回一句提示。
- 本机演示 IM `scripts/channel_lab/` 按插件协议重做,展示流式与卡片。

## Impact

`src/adapters/im/transport.hpp`、`im/plugin/plugin_transport.*`、`host/remote_control/remote_control_hub.*`、
`channel_question_bridge.*`、`host/channels/core/{cards,projection,projection_stream,conversation_cards,commands,...}`、
`apps/daemon/im_channels.cpp`、设置页卡片说明。内置七个平台与不声明能力的插件逐字不变。
