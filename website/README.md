# ACECode 官网首页

纯静态页面，没有构建步骤。把整个 `website/` 目录放到任意静态服务器即可。

```
website/
  index.html            页面
  assets/site.css       样式
  assets/boot.js        首屏前标记脚本可用（点阵标题由 WebGL 接管）
  assets/matrix.js      点阵粒子（WebGL2，手写，无第三方库）
  assets/site.js        顶栏、下载按钮、版本清单、能力索引联动、终端演示
  assets/fonts/         寒蝉点阵体子集（SIL OFL，许可证同目录）
  tools/subset_pixel_font.py   重新裁剪点阵字体
```

本机预览：`python -m http.server 5288 --directory website`，打开 http://localhost:5288 。

## 部署注意

- 页面只加载同源的 CSS / JS / 字体，没有内联脚本和内联样式。版本清单从 `<html data-manifest>` 指向的地址读取（默认 `https://acecode.cc/aceupdate.json`，已开放跨域）；CSP 需要放行它的 `connect-src`。清单压缩后约 110 KB，比页面本身还大，所以在页面加载完、浏览器空闲时才去取；读不到时保留页面里写好的版本号、日期和包大小，发版后顺手改一下 `index.html` 里的默认值即可。
- Windows 用户的主按钮直接下载 `https://acecodedownload.b-cdn.net/v<版本>/acecode-windows-x64.zip`；其他系统和手机指向下载页 `https://acecode.cc/download/`。
- 改了首屏点阵文字或 `.led` 里的数字后，先改 `tools/subset_pixel_font.py` 里的字表，再从下载页的字体分片重新裁剪：`python tools/subset_pixel_font.py <下载页 assets/fonts 目录> assets/fonts`。

## 页面里的数字从哪来

- 25 MB:1.0.42 的 `acecode-1.0.42-windows-x64.zip`（25,850,396 字节，按 MiB 取整）；页面运行时按清单里的 `windows-x64` 包重新计算。
- 约 43 MB、140 个文件：同一个 zip 解压后的合计（44,948,665 字节）。
- 6 种构建：清单里每个版本的 Windows / macOS / Linux 各 x64、ARM64 六个包；UOS / Deepin 专用包见 1.0.x 更新记录。
- 能力索引只写帮助文档和更新记录里已经公开的功能；Windows 电脑操控按更新记录标注为实验性。

## 点阵粒子

一组粒子在六个形态之间随滚动变形：首屏标题、内核、能力星图、星野、三层边界、A> 标志。形态的位置和大小取自页面中带 `data-stage="0~5"` 的元素，滚动进度取自 `data-stage-section` 段落的位置。帧时间持续超过 26 ms 时先降到 1 倍像素密度，再逐步减少粒子数。

系统设置了「减少动态效果」（远程桌面常见）时不会关闭效果，只放慢时间、去掉视差、减弱鼠标透镜，终端演示不再逐字打字。

调试参数（截图对比用）：

| 参数 | 作用 |
| --- | --- |
| `?t=4` | 固定动画时间，画面可复现 |
| `?shape=2` | 固定在某个形态（0~5） |
| `?intro=0` | 跳过开场 |
| `?quality=low` | 低画质（9000 个粒子、1 倍像素密度） |
| `?motion=full` | 无视系统的「减少动态效果」，在远程桌面里也能看到完整效果 |
| `?gl=0` | 模拟浏览器不支持 WebGL，检查文字标题回退 |
