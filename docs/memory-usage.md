# 桌面版的内存占用

2026-12-29 在 Deepin 25(x64,Chromium 139,软件渲染,刚打开停在首页)上量的。

## 先看对数字

系统监视器一般把每个进程的占用(RSS)直接相加。Chromium 有十来个进程,共用的程序文件被重复算了十几遍,所以看着特别大。要看实际占了多少,用 `/proc/<pid>/smaps_rollup` 的 `Pss`(共用部分按比例分摊)相加:

| | 实际占用(PSS) | 各进程相加(RSS) |
| --- | --- | --- |
| WebKitGTK 显示界面 | 496 MB | 692 MB |
| Chromium 显示界面 | 506 MB | 962 MB |

换成 Chromium 没有多占内存,只是进程多。其中一百多兆是 Chromium 程序文件的缓存,内存紧张时系统可以直接丢掉。

## 已经做的

- **模型目录不常驻**:`models_dev/api.json` 有 6.7 MB,展开成 JSON 对象要四十多兆,以前每个项目的后台服务各留一份。现在按厂商压缩着放([models_dev_archive.hpp](../src/adapters/provider/models_dev_archive.hpp)),查一个模型只展开那个厂商(`current_provider_entry`);`current_registry()` 每次现展开整份,**用完就放,不要存起来**。
- **不链接 WebKitGTK**:界面用 Chromium 显示时用不到它,链接着却会连同 GStreamer、LLVM 一起加载,白占二十多兆。现在真要用它显示界面时才加载([linux_webkit_lazy.hpp](../src/apps/desktop/linux_webkit_lazy.hpp)),两种内核都没有时改用系统浏览器打开界面。
- 在 glibc 上放掉一大批零碎对象之后要调 `return_free_memory_to_system()`([free_memory.hpp](../src/base/utils/free_memory.hpp)),否则进程占用降不下来。

前两项做完,同样停在首页时从 506 MB 降到 441 MB:后台服务 79 → 45,桌面壳 64 → 37。

## 试过、不值得做的

每一项的测量误差约 6 MB:

| 做法 | 结果 |
| --- | --- |
| 不预备空闲的网页进程(`SpareRendererForSitePerProcess`) | 少 6 MB,新开网页变慢 |
| 网络服务并进主进程(`NetworkServiceInProcess2`) | 少 15 MB,它崩溃会带走整个界面,也失去沙箱 |
| 显卡进程并进主进程(`--in-process-gpu`) | 没有减少 |
| 最小化时通知页面「内存紧张」并回收脚本内存 | 少 15 MB |
| 桌面壳初始化 GTK 时不探测 3D(`GDK_GL=disable`),不加载显卡驱动 | 壳少 17 MB,但 Chromium 主进程自己也要加载同一套,总数不变;退回 WebKitGTK 时还会失去硬件加速 |

## 冷内存

启动时用过、之后再没碰过的内存接近一半。最小化后让内核把它们移出去,实际占用从 522 MB 降到 198 MB(移到压缩 swap 的有 190 MB,压完约 65 MB);恢复窗口 0.13 秒画出来,之后用着是 283 MB。

普通用户就能做:cgroup v2 下,自己的 `systemd --user` 作用域里的 `memory.reclaim` 归自己所有,写入要回收的数量即可(内核 5.19 以上)。代价在读回的时候:300 MB 全部读回,压缩 swap(zram)0.13 秒,磁盘上的 swap 2.8 秒。没有 swap 时只能丢掉文件缓存。目前没有做进程序。

## 多个应用共用一个浏览器

三个小应用(每个约 20 MB 脚本数据):

| | 实际占用 | 进程数 |
| --- | --- | --- |
| 一个应用 | 335 MB | 12 |
| 三个应用,各开各的浏览器 | 560 MB | 36 |
| 三个应用,共用一个浏览器 | 381 MB | 14 |

共用时每多一个应用只多二十多兆,就是它自己的网页进程。主界面和侧边栏网页已经是这样共用的。不同的程序之间共用,需要一个程序持有浏览器、替别的程序转发指令(控制浏览器的管道只有一对),代价是浏览器一崩全部一起重来,启动参数和内核版本也必须相同。
