# Windows 预编译依赖包(离线开发)

ACECode 的第三方库平时由 vcpkg 在配置工程时从源码编出来:要联网,第一次要十几分钟,机器上还得有 vcpkg、Python 和 pnpm。预编译依赖包把这些事在一台联网的机器上一次做完,打成一个压缩包。拿到包的机器只要装了 Visual Studio 的 C++ 生成工具和 CMake,就能直接编 ACECode 本体,不联网。

只用于 Windows x64 上的开发。发版和 CI 仍然用 vcpkg 的静态库,这套东西不参与。

## 在离线机器上使用

### 要准备的三样

| 东西 | 说明 |
|---|---|
| 源码 | 整个仓库目录,**要带上 `external/cpp-mcp` 子模块的内容**(直接打包工作目录即可;`git archive` 不会带子模块)。`web/dist`、`external/ftxui` 可以不带。`.git` 不带也能编能跑,但有三十来个单元测试靠它找仓库根目录,不带时这些用例会报 `Cannot find repository root` |
| 依赖包 | 解压到任意位置,路径里最好不要有中文和空格 |
| 编译环境 | Visual Studio 或它的生成工具,勾选「使用 C++ 的桌面开发」;CMake 3.20 以上(Visual Studio Installer 里的「用于 Windows 的 C++ CMake 工具」也行) |

Ninja 在依赖包里,不用另装。Python、pnpm、git、vcpkg 都不需要。

### 一键脚本

双击 `scripts\devkit\ace.cmd`,按菜单选:

| 选项 | 做什么 |
|---|---|
| 1 桌面版 | 编译并启动 ACECode 桌面版 |
| 2 终端版 | 编译并启动终端界面,工作目录是源码根目录 |
| 3 只编译 | 桌面版和终端版都编译,不启动 |
| 4 单元测试 | 编译 `acecode_unit_tests` |
| 5 清理 | 删除 `build\devkit-*` 构建目录 |
| D | 在 RelWithDebInfo 和 Debug 之间切换 |

第一次编译是全量的,之后改了代码再选同一项只编改动的部分。也可以带参数直接用:`ace.cmd desktop`、`ace.cmd tui`、`ace.cmd build`、`ace.cmd test`、`ace.cmd clean`,后面加 `debug` 用 Debug 构建。

脚本按这个顺序找依赖包:环境变量 `ACECODE_DEVKIT_DIR` → 上次用过的位置 → 源码目录里名字带 `devkit` 的文件夹 → 源码目录旁边名字带 `devkit` 的文件夹。都没有就让你把文件夹拖进窗口。所以最省事的做法是把依赖包解压在源码目录旁边。

构建目录是 `build\devkit-RelWithDebInfo` 和 `build\devkit-Debug`,程序就在里面。

### 不用脚本

在「x64 Native Tools Command Prompt」里:

```bat
cmake -S . -B build\devkit -G Ninja -DCMAKE_MAKE_PROGRAM=D:\acecode-devkit\tools\ninja.exe ^
      -DCMAKE_BUILD_TYPE=RelWithDebInfo -DACECODE_DEVKIT_DIR=D:\acecode-devkit -DACECODE_BUILD_DESKTOP=ON
cmake --build build\devkit --target acecode
```

不加 `-G` 和 `-DCMAKE_MAKE_PROGRAM` 时 CMake 用默认的 Visual Studio 生成器,编译时加 `--config RelWithDebInfo`;这条路只验证过配置和小目标的 Debug / Release 构建,整个工程没有用它编过。设了环境变量 `ACECODE_DEVKIT_DIR` 之后也可以用 preset `windows-x64-devkit` / `windows-x64-devkit-debug`(需要 PATH 里有 ninja)。

不要同时传 `CMAKE_TOOLCHAIN_FILE`,依赖包自己带着。

配置和之后每次编译要在同一种命令行里做。中文版 Visual Studio 没装英文语言包时,编译器输出的「包含文件」提示是中文,它的编码跟着命令行的代码页走;配置时记下的写法和编译时对不上,Ninja 就认不出头文件依赖,改了头文件不会重编。一键脚本始终在 UTF-8 代码页下做这两步,所以没有这个问题。

### 和平时的构建有什么不同

| 平时 | 用依赖包时 | 影响 |
|---|---|---|
| 第三方库是静态库,链进 exe | 是 DLL,编完自动拷到每个 exe 旁边 | 产物只能在开发机上跑,不能拿去发版 |
| 运行库静态链接,Debug 用调试版运行库 | 所有配置都用动态的发布版运行库 | Debug 构建仍然不优化、断言生效、能单步,但没有调试堆和迭代器越界检查 |
| 网页界面在配置时由 `web/dist` 生成 | 没有 Python 或没有 `web/dist` 时,用包里预先生成的那份 | 改了前端要看到效果,得本机有 pnpm 和 Python,自己 `pnpm build` 后重新配置 |
| 桌宠页面在编译时由 Python 生成 | 没有 Python 时用包里预先生成的那份 | 同上 |

Debug 也用发布版运行库,是因为调试版运行库不允许随包分发,而且必须和编出 DLL 的那套工具集版本对得上,换一台机器基本用不了。

### 常见报错

| 提示 | 原因和处理 |
|---|---|
| `The dependency kit was made for other third-party versions` | 源码升级了第三方库而依赖包还是旧的。下面会列出哪一项对不上,找维护的人要新包。只想先试试可以加 `-DACECODE_DEVKIT_ALLOW_STALE=ON` |
| `This build directory was configured without this dependency kit` | 这个构建目录以前用别的方式(或另一份包)配置过,工具链文件定了就不能换。换一个新目录,或者在脚本里选「清理」 |
| `The dependency kit is x64 but the compiler targets X86` | 开错了命令行,用 x64 的那个 |
| `The dependency kit holds MSVC binaries` | 包里是 MSVC 编的库,MinGW / clang 用不了 |
| `error STL1011: The /await compiler option, <experimental/coroutine> ... are deprecated` | 和依赖包无关。Visual Studio 2026 的 14.5x 工具集不再接受 ACECode 一处源码用到的旧协程头,平时的构建换这个编译器也一样失败。换 14.4x 或更早的工具集(Visual Studio 2022) |

## 制作依赖包

在一台能联网、平时就能正常编 ACECode 的 Windows 机器上:

1. 子模块齐全(`git submodule update --init --recursive`)。
2. 在 `web/` 里 `pnpm install && pnpm build`,包里的网页界面取自这一步的产物。
3. 设好 `VCPKG_ROOT`,PATH 里有 Python 3。
4. 运行:

```bat
scripts\devkit\build_windows_devkit.bat D:\out\acecode-devkit-x64
```

得到 `D:\out\acecode-devkit-x64` 和同名的 `.zip`,把 zip 带走。`D:\out\acecode-devkit-x64-work` 是中间目录,可以删。第一次要等 vcpkg 把库编一遍,之后有缓存就很快。

### 用哪个工具集做

从哪个 Visual Studio 的开发者命令行启动脚本,包就用哪套工具集编;直接运行则用机器上最新的正式版。**尽量用手头最老的那套。**

- 使用方的编译器和包一样新或更新:直接用。
- 使用方更旧:也能用。这时构建会把包里带的 VC 运行库拷到每个 exe 旁边,因为那台机器系统里装的运行库可能比 DLL 需要的旧。

第二种情况多一层依赖,所以包越老越省心。

### 什么时候要重做

使用方在配置时会核对下面几项,对不上直接报错,不会等到编译时才出莫名其妙的错:

- `vcpkg.json` 里依赖和特性的名字(ACECode 自己的版本号、描述文字、书写顺序都不算)
- `vcpkg-configuration.json` 的 baseline
- `ports/ftxui/vcpkg.json` 的版本和 port-version(ftxui 子模块每次变更都要求同步升 port-version,所以它能代表子模块的提交)
- winpty、webview、WebView2 SDK 的版本(写在 `cmake/acecode_winpty.cmake` 和 `cmake/acecode_desktop.cmake` 开头)

只是前端或桌宠资源变了不强制重做,但没有 Python / pnpm 的机器看到的仍是旧界面,想让他们跟上就重做一份。

## 包里有什么

```
acecode-devkit-x64/
  devkit.cmake   清单:triplet、工具集与运行库版本、上面那几项依赖版本
  vcpkg/         vcpkg 的工具链文件 + installed/x64-windows-devkit(头文件、导入库、DLL、PDB、CMake 配置)
  src/           winpty、webview、WebView2 SDK 的源码,原本由 CMake 在配置时联网拉取
  generated/     预先生成的网页资源与桌宠源文件
  redist/        VC 运行库 DLL
  tools/         ninja.exe 和它的许可证
```

## 实现上的几个决定

改 [cmake/acecode_windows_devkit.cmake](../cmake/acecode_windows_devkit.cmake) 之前先看这几条。包的结构只在这个文件里定义,制作和使用是同一份代码的两个入口。

- **为什么是 DLL。** 静态库被比它旧的工具集链接时会缺 STL 内部符号(`__std_*` 开头的 LNK2019)。DLL 在制作时就链接完了,使用方只碰导入库。ftxui 的端口默认只出静态库,专用 triplet [cmake/vcpkg-triplets/x64-windows-devkit.cmake](../cmake/vcpkg-triplets/x64-windows-devkit.cmake) 里的 `ACECODE_FTXUI_ALLOW_SHARED` 会放开它,其它 triplet 不受影响。
- **运行库跟着变。** 依赖是动态运行库的 DLL,本体每个目标都必须一致,否则 `std::string` 会在一个模块的堆上分配、在另一个模块的堆上释放。各目标一律引用 `ACECODE_MSVC_RUNTIME_LIBRARY`,新加目标不要再写死 `MultiThreaded...`;漏了的话链接时报 LNK2038。
- **包里带 vcpkg 的工具链文件。** 关掉清单模式后它不调用 vcpkg.exe,只负责让 `find_package` 找到包里的库,行为和平时一致。
- **DLL 用 `cmake -E copy_if_different` 拷。** vcpkg 自带的做法是 PowerShell 脚本,组策略限制脚本执行的机器上每次链接都会失败。新加一个定义可执行目标的目录时,在它的 CMakeLists.txt 结尾调一次 `acecode_devkit_deploy_runtime()`。
- **VC 运行库只在使用方更旧时才拷。** 使用方更新时拷过去,exe 旁的旧运行库会盖住系统里更新的那份。
- **工具集版本以产物为准。** 清单里的版本读自 DLL 的 PE 头,不是配置时的编译器。vcpkg 默认自己挑最新的 VS,制作脚本靠在 triplet 副本里写 `VCPKG_PLATFORM_TOOLSET_VERSION` 把它钉到当前命令行;`VCPKG_VISUAL_STUDIO_PATH` 在 VS 装在小写盘符路径的机器上匹配不上,别换回去。
- **一键脚本只用包里的 Ninja。** 有了它,CMake 不必认识那台机器上的 Visual Studio 版本,只要命令行里有编译器;脚本因此只有一条构建路径,制作时找不到 ninja 直接报错。
- **依赖比对不拿 CMake 输出的 JSON 文本去比。** 不同版本的 CMake 排版不一样,所以逐项取名字自己拼成 `cpr,curl+websockets,...`,报错时也能直接看出差在哪。
- **一键脚本必须是纯 ASCII。** cmd 按块读批处理,UTF-8 的中文跨块时会被读坏,`goto` 之后会把半句话当命令执行。界面文字在 [scripts/devkit/ace.zh.txt](../scripts/devkit/ace.zh.txt),脚本启动时读进变量。脚本里的变量一律 `ACE_` 开头:`CD`、`CC` 这类短名字会盖掉 cmd 的当前目录变量和 CMake 认的编译器环境变量。

## 验证过什么(2026-12-01)

都在不带 `.git`、`web/dist`、ftxui 子模块的干净源码副本上做,PATH 只留系统目录和 CMake。

| 组合 | 做到哪一步 |
|---|---|
| 包用 14.51 编,使用方 14.39(更旧,要拷运行库) | 一键脚本全量编译 RelWithDebInfo 与 Debug(终端版 + 桌面版),两种构建都跑过 `--version` 和 daemon 取网页界面;单元测试全量 7394 个:源码带着 `.git` 时 7380 个通过、14 个按设计跳过;不带时另有 35 个靠它找仓库根的用例失败 |
| 包用 14.39 编,使用方 14.44(更新,不拷运行库) | 一键脚本全量编译 RelWithDebInfo,跑过 `--version` 和 daemon 取网页界面 |
| CMake | 4.1.1 全程;3.28 与 3.29 只做配置 |
| 没有 Python | 配置,以及 Visual Studio 生成器下小目标的 Debug / Release 构建;包里预先生成的两份源文件与有 Python 时生成的逐字节相同 |

没有验证的:比 14.39 更旧的编译器(手头没有);整个工程用 Visual Studio 生成器编;ARM64。
