# ACECode 官网首页（王牌战机版）

ACE 是王牌飞行员。整页是对一架战机的「绕机一周」：每一段用一个部位的特写，对上产品的一件事。

| 段落 | 特写 | 说的事 |
| --- | --- | --- |
| 首屏、内核 | 加力燃烧的尾喷口 | 原生 C++，下载约 25 MB |
| 能力 | 大坡度转弯的机翼 | 出厂自带的八项能力 |
| 使用方式 | 掀开座舱盖的座舱 | 桌面版、终端、网页、命令行 |
| 安全 | 起落架上的保险销飘带 | 权限模式、命令沙盒、安全中心 |
| 下载 | 离地爬升的背影 | 下载按钮、ACEModel |

纯静态页面，没有构建步骤。把整个 `website_new/` 目录放到任意静态服务器即可。

```
website_new/
  index.html              页面
  assets/site.css         样式
  assets/boot.js          首屏前标记脚本可用、是否放缓动效
  assets/site.js          顶栏、下载按钮、版本清单、页内导航、点火开场、火焰
  assets/fonts/           标题字体子集（思源黑体 900，SIL OFL，许可证同目录）
  assets/media/           照片（WebP）、火焰遮罩、界面截图
  tools/build_assets.py   重新裁字体、提取火焰遮罩、转换图片
```

本机预览：`python -m http.server 5289 --directory website_new`，打开 http://localhost:5289 。

## 部署注意

- 页面只加载同源的 CSS / JS / 字体 / 图片，没有内联脚本和内联样式。版本清单从 `<html data-manifest>` 指向的地址读取（默认 `https://acecode.cc/aceupdate.json`）；CSP 需要放行它的 `connect-src`。
- 清单读不到时保留页面里写好的版本号、日期和包大小。发版后顺手改 `index.html` 里的默认值：`<html data-default-version>`、两处 `data-version`、`data-release-date`、两个下载按钮的 `href`。
- Windows 用户的主按钮直接下载清单里 `windows` / `x64` / `zip` 那个包；其他系统和手机指向下载页 `https://acecode.cc/download/`。

## 页面里的数字从哪来

- 25 MB：清单里 1.0.44 的 `acecode-windows-x64.zip`（26,173,600 字节，按 MiB 取整）；页面运行时按清单重新计算。
- 约 43 MB：沿用旧首页对 1.0.42 Windows 包解压后的统计（44,948,665 字节），1.0.44 没有重新量过。
- 6 种构建：Windows、macOS、Linux 各 x64、ARM64。
- 能力、使用方式和安全三段的文字沿用旧首页，只写帮助文档和更新记录里已经公开的功能。

## 改文案之后

标题字体只包含 `h1`、`h2` 和带 `display` 类的元素里出现过的字。改了这些文字后重新裁一次，否则新字会退回系统字体：

```
python tools/build_assets.py fonts
```

## 照片和火焰

- 六张战机照片由 Codex 生成（机型虚构，没有任何国籍标志），原图 1672×941。首屏那张先定稿，其余几张把它当风格参考，所以光线和涂装一致。
- 首屏的火焰不是视频：`site.js` 用 WebGL 在静帧上做扰动。`hero-flame-mask.png` 标出火焰和尾流的范围，着色器只在这个范围里移动取样位置，再叠一层顺着气流走的明暗。换了首屏照片后要重新提取遮罩（`python tools/build_assets.py mask`），并核对 `site.css` 里 `.hero-flame` 和 `site.js` 里 `FLAME_RECT` 的范围。
- 浏览器不支持 WebGL 时只显示静帧，其余不受影响。

## 动效

系统设置了「减少动态效果」（远程桌面常见）时不会关闭效果，只是放缓：火焰变慢变弱，去掉点火时的闪光和滚动时照片的错位。

调试参数（截图对比用）：

| 参数 | 作用 |
| --- | --- |
| `?motion=full` | 无视系统的「减少动态效果」 |
| `?intro=0` | 跳过点火开场 |
| `?gl=0` | 不启用火焰，只看静帧 |
| `?t=2` | 固定火焰的时间，画面可复现 |
