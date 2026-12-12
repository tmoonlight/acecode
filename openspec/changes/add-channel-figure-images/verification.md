# 验证记录(2026-12-12)

## 按原文顺序发送图文

- 修改前，10 个定向用例中 5 个复现草稿提前显示后文、定稿标记和顺序问题。修改后 10 个通过。
- Windows Release 编译 `acecode`、`acecode_unit_tests`。通道、插件、出图和出站队列相关的
  330 个 C++ 用例中 328 个通过，2 个 WhatsApp 用例因缺少 npm 依赖或需要显式联网而跳过。
- 原版 `scripts/channel_lab` 运行 23 个 Python 用例，22 个通过，Windows 跳过 POSIX 启动脚本用例。
- 隔离 daemon 接本机模拟流式模型，使用原版演示 IM，通过 Edge 页面发送消息。首段之后依次收到
  visual PNG (692×272)、第二段、mermaid PNG (496×131)、尾段。五条消息引用同一次输入，
  草稿只出现首段，后文无重复。实时页面和刷新后顺序相同，图号仅出现在卡片下方。
- 本轮未运行全量测试，未验证外部 IM 服务或其他操作系统。下方为改顺序之前的历史记录。

---

## 自动测试

- `acecode_unit_tests` 全量 7691 个通过;收尾改动后消息通道相关 159 个复跑通过(ChannelCards、ChannelImage、
  FigureRenderer、RichOutbound、RichRouter、PluginTransportTest、PluginCapabilitiesParse、ImChannelPluginEndToEnd、
  ImChannelsEndToEnd、ChannelFiguresContext、ConfigChannelImages、InlineVisualBlocks、ChannelOutbound、ChannelRouter、
  RemoteControlHub)。
- `pnpm test`(web)通过;`python scripts/channel_lab/test_lab.py` 23 个通过(POSIX 启动脚本用例在 Windows 跳过)。
- 静态闸门 check_layers / check_ownership / check_file_size / check_doc_paths / validate_map 通过。

## 真实 daemon + 演示 IM(Windows,系统 Edge,隔离用户目录,真实模型)

`lab.py --acecode build/proxy-auth-tests/acecode.exe --web-dir <vite build 输出>`,无头浏览器驱动演示 IM:

- visual(SVG 三个方框加箭头):正文变成「[图 1]」+ 说明,随后一条图片消息 1370×171、21 KB,图与 Web 里一致。
- mermaid 流程图:1052×131、22 KB;Chart.js 柱状图(带脚本):1462×559、45 KB,中文、坐标轴、数值标签完整。
- `--image-limit-kb 20`:Chart.js 折线图 + 渐变标题条从 2 倍截图退回 1 倍并减到 256 色,702×370、14 KB(base64 19.6 KB)。
- 回合进行中(三次 glob 调用)从 IM 再发一条:日志 `[turn/steer] committed input to active turn`,消息带
  `turn_steer` 落在同一回合中间,最终回复按插话要求收尾;纯文字回复已结束时发来的消息照常成为下一回合。

- 纯文字回复写到一半时插话:回复写完后插话落盘(带 `turn_steer`,同一 `turn_id`),回合继续并按插话收尾,
  没有丢消息。
- 网页不带渲染页(隔离 daemon 用 configure 时嵌入的旧网页):`/visual-render.html` 返回首页 200,
  图按「打开的不是渲染页」退回占位文字,没有把首页截图发出去。
- 图里脚本用 `Date.now()` 忙等:20 秒后按超时退回文字,没有残留的 Edge 进程,临时目录已删除。

## 过程中发现并修掉的

- 浏览器启动挂了「结束即杀进程树」:Edge 启动器 50 毫秒就退出,截图进程被一起杀掉,永远写不出截图。
- 新版无头 Edge 把沙箱 iframe 放进单独进程,虚拟时间截图时 visual 整张空白(mermaid 不受影响):
  加 `--disable-features=IsolateSandboxedIframes`;截图整张同色时按失败退回文字。
- 只关掉进程树之后,脚本卡死的图会留下 18 个 Edge 进程(手动实测):改为 `tree_done` 等截图、超时结束整棵树。
- 旧网页对 `/visual-render.html` 返回首页:加「源码取过没有」的检查。

## 没做 / 没验证

- macOS / Linux 的浏览器查找与截图没实测;没有 Edge / Chrome 的机器只会退回文字。
- 回合报错或被停止时还没读到的 IM 插话会被丢弃(网页由前端重新排队,IM 没有这一层)。
- 网页上要等模型读到插话才显示,不是发出即显示。
- 内置七个平台(飞书、钉钉、Telegram 等)不发图片消息;内网真实 IM 未验证。
