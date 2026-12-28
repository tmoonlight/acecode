# 启动浮窗

桌面版启动到首屏就绪之间显示的图标动画。Windows 与 Linux 播同一套动画,macOS 没有浮窗。

- **时间轴**是纯函数([splash_animation.cpp](../../src/apps/desktop/splash_animation.cpp),512 视口单位,与 `assets/branding/acecode-icon.svg` 一致):开场约 1 秒把图标组装出来(方砖弹大 → 波浪升起 → 'A' 擦入 → '>' 砸上),读取期间只有波浪在跑,首屏就绪后波浪落回静止形状,0.28 秒时交出主窗口、0.43 秒淡出完毕。首屏在开场播完前就绪时,收尾推迟到开场结束。
- **绘制**按平台各一份,同一个函数签名:Windows 用 GDI+([splash_icon_painter_win.cpp](../../src/apps/desktop/splash_icon_painter_win.cpp),安装程序也用它),Linux 用 cairo([splash_icon_painter_linux.cpp](../../src/apps/desktop/splash_icon_painter_linux.cpp))。改图标 SVG 或时间轴里的形状要三处一起改。
- **窗口**都由一条独立线程创建和重画。启动期间主线程要同步等配置、工作区、后台服务和浏览器,**不要**把动画挪回主线程或改成主线程计时器。
- `finish()` 的回调在绘制线程上触发,main.cpp 经 `host.dispatch` 回主线程;`close()` 之后不再触发。画不了动画或播到一半和显示服务器断开时,首屏就绪照样会交出主窗口。

## Linux

[splash_window_linux.cpp](../../src/apps/desktop/splash_window_linux.cpp),GTK 只能在主线程用,所以绘制线程自己开一条 X11 连接,不碰 GTK / GDK:字体名、工作区、缩放由主线程在起线程之前读好。

- Wayland 会话里走 XWayland。这时拿不到 X 坐标系下的工作区,所以不给位置,由窗口管理器把启动画面放在中间;缩放取 X 资源的 `Xft.dpi`。
- 没有 X、或没有带透明度的视觉时退回 GTK 静态图标(`splash_screen.cpp`)。
- 没有合成器时窗口不能半透明,按方砖和状态条裁切窗口形状,没有震动和淡出。形状**不要**跟着飞进来的 '>' 变:它经过的地方会在下面的窗口上留残影;这时窗口也不能有背景色,改形状会先涂背景,整块闪黑。
- 每帧只送有变化的行,并等一次服务器应答再画下一帧,远程连接不会积压画面。
- 计时从窗口真正上屏开始,否则开场头几帧看不到。
- 浮窗不接受焦点、不挡鼠标、不进任务栏。

纯计算(尺寸、裁切形状、变化行、缩放)在 [splash_window_geometry.cpp](../../src/apps/desktop/splash_window_geometry.cpp)。

## 测试

`tests/desktop/splash_animation_test.cpp`(时间轴与图标像素,设 `ACECODE_SPLASH_DUMP_DIR` 可导出逐帧对照图)、`tests/desktop/splash_window_geometry_test.cpp`。Linux 上画图标的用例要 `-DACECODE_BUILD_DESKTOP=ON` 才编。
