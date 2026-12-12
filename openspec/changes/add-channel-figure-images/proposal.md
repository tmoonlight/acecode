## Why

消息通道里,模型画的图(```visual / ```mermaid)只剩一行「请在桌面版或网页中查看」或一段源码,
在 IM 里看不到图。IM 只能显示图片,不能运行 HTML / 脚本。另外会话忙时 IM 发来的消息只能排队,
要等回合结束才进到会话里,不像正常对话。

## What Changes

- 插件在 `cards` 里声明 `image` 时，按回复原序发送文字与顶层 visual / mermaid 图片。每张图
  单独发一条 `image` 卡片，沿用原有字段。草稿只展示首图前的文字，纯图回复不发文字。
- 工具结果里的图片(网页上的「已查看 N 张图像」:浏览器 / 桌面截图、`show_image`、MCP 返回的图)在工具
  结束时各发一条 `image` 卡片,`kind` 为 `viewed`、标题「已查看图像」,`image_generate` 的为 `generated`、
  「已生成图像」,都带原生工具名与 `tool_call_id`,让 IM 用户知道 AI 看了图;回复里附带的图片是 `attachment`。
- daemon 用系统的 Edge / Chrome 无头模式打开自带的渲染页 `/visual-render.html` 截图
  (源码经一次性地址 `/api/visual-render/<token>` 取,60 秒过期),visual 仍画在 `allow-scripts` 沙箱里。
- 全局设置 `channel_images.max_base64_bytes`(默认 300 KB,16 KB 到 20 MB)与插件能力
  `max_image_base64_bytes` 取较小者;超过时依次减色(256 / 64 色)、改 JPEG、退回 1 倍、按 3/4 缩小到
  长边 480,最后 16 色或更粗的 JPEG。`channel_images.browser` 可指定浏览器。
- 画不出来(没有浏览器、脚本超时、截图空白、网页里没有渲染页、压不到上限)时退回原来的文字:
  visual 占位行、mermaid 源码。
- 消息来自收图片的 IM 时,请求上下文加按需分节 `channel_figures`,告诉模型图里的交互在 IM 里不可用。
- `host_features` 加 `image_cards`。
- 会话正在跑回合时,IM 发来的纯文字(不以 `/` 开头、不带附件)走插话(steer)进入当前回合,
  与 Web 回复中按 Enter 相同:模型在当前工具调用或这段回复结束后读到并在同一回合回答,
  那一刻才进记录、在网页上出现;回合报错或被停止前没读到的会被丢弃(引擎现有行为)。

## Capabilities

- `im-channels` 覆盖插件通道的图文顺序、草稿收尾与失败回退。原先的正文标记和文末追加图片
  会让图后的解释先于图片出现，改由发送端按位置拆分，演示 IM 无需改动。

## Impact

`src/base/image/channel_image.*`(新)、`src/host/channels/core/figure_renderer.*`(新)、
`domain/llm/inline_visual_blocks.*`、`host/channels/core/{cards,projection,projection_stream,conversations}`、
`adapters/im/{transport,plugin/plugin_transport}`、`apps/web/routes/routes_channels.cpp`、`apps/daemon/im_channels.cpp`、
`base/config`、`engine/agent/request/*`、`web/visual-render.html` + `web/src/visualRender.js` + `vite.config.js`、演示 IM。
不声明 `image` 的插件与内置平台的出图行为不变;插话对所有平台生效。
