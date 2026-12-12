## 1. 出图

- [x] 1.1 `find_inline_figure_blocks`(visual + mermaid,带源码)
- [x] 1.2 `channel_image`:裁边、空白判定、调色板 PNG、按上限逐级压缩
- [x] 1.3 `figure_renderer`:找浏览器、拼参数、截图、一次性源码表;渲染页与路由
- [x] 1.4 投影:定稿切图、草稿标记、`image` 卡片、附件图片、失败退回文字
- [x] 1.5 设置 `channel_images`、插件能力 `max_image_base64_bytes`、`host_features` 的 `image_cards`
- [x] 1.6 请求上下文按需分节 `channel_figures`
- [x] 1.7 工具结果里的图片标成 `viewed` / `generated`,带标题、工具名与 `tool_call_id`

## 2. 插话

- [x] 2.1 忙时纯文字走 steer,被拒退回排队

## 3. 演示与文档

- [x] 3.1 演示 IM 画 `image` 卡片(点开看大图);`lab.py --image-limit-kb` / `--web-dir`
- [x] 3.2 docs/channel-platform-plugin.md「Figures and images」、docs/channels.md 插话说明、CLAUDE.md 摘要

## 4. 按回复顺序发送图文

- [x] 4.1 补充顺序、草稿、首图、连续图片、失败回退和无图片能力的回归测试，验证旧行为
- [x] 4.2 出站投影按图切分并按原序入队，流式草稿停在首图前，保留引用和原有卡片字段
- [x] 4.3 同步模型提示、插件协议和接入指南，说明后文等待出图与旧版本差异
- [x] 4.4 运行通道相关测试并用未修改的演示 IM 验证图文顺序，记录结果
