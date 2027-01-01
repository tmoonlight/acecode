# 正式发布产物约定

`.github/workflows/package.yml` 的 `v*` 标签构建必须生成下列 17 个用户下载包。发布任务通过 `scripts/verify_release_assets.py` 检查每个文件只有一个非空副本，并拒绝不属于当前版本的包、未签名包或重名文件；检查失败时不创建 GitHub Release。

发布前先检查 `assets/models_dev/MANIFEST.json` 的快照时间不超过 30 天。刷新模型目录后必须执行 `pnpm --dir web sync:provider-logos`，同步官方图标与生成映射，再运行前端全量测试和构建；目录、图标 manifest 和映射的提供商数量必须一致。图标仍执行去重、单文件 100 KiB 和总量 576 KiB 上限，以及脚本/远程内容拒绝检查。

各平台打包可以与测试并行。发布任务还必须等待同一提交在 master 上的 `test.yml` 检查全部成功；测试缺失、失败或超时都不能发布。

发布步骤在 `.github/workflows/publish-release.yml`，由 `package.yml` 在标签构建后调用。参数 `skip_tests`（默认 `false`）
表示不等测试直接发布，只在项目负责人明确要求时使用：

- 打标签时跳过：`gh workflow run release-tag.yml -f version=<版本> -f skip_tests=true`。直接推送标签的构建没有这个参数，一律等测试。
- 包已经打好、只差发布：`gh workflow run publish-release.yml -f release_tag=v<版本> -f package_run=<package.yml 运行编号> -f skip_tests=true`。
  它会核对那次运行打的就是这个标签的提交，安装包清单检查照常执行；先取消原来那次运行，免得它随后再发布一遍。

| 平台 | 架构 | 必需文件 |
| --- | --- | --- |
| Windows | x64、arm64 | `acecode-windows-<arch>.zip` |
| Linux | x64、arm64、armv7 | `acecode-linux-<arch>.tar.gz` |
| UOS / Deepin | x64、arm64 | `acecode-linux-deepin-<arch>.tar.gz` |
| Linux 自动更新 | x64、arm64 | `acecode-<version>-linux-<arch>-update.zip` |
| macOS | x64、arm64 | `acecode-macos-<arch>.tar.gz` |
| macOS 安装器 | x64、arm64 | `ACECode-<version>-macos-<arch>.dmg` 和 `.pkg` |
| macOS 自动更新 | x64、arm64 | `ACECode-<version>-macos-<arch>-update.zip` |

Deepin 构建是发布任务的必需依赖，不能因已有普通 Linux 包而跳过。它替代原 Linux old 流水线，保持 GLIBC 2.28 基线；x64/arm64 开启 `ACECODE_DEEPIN`，使用 WebKitGTK 4.0 和 DTK 5。Deepin ARMv7 自 1.0.7 之后不再发布；发布检查会把混进来的 `acecode-linux-deepin-armv7.tar.gz` 当作意外资产拒绝。依赖及升级方式见 [UOS / Deepin 专用构建](deepin-desktop.md)。macOS 正式发布同时要求 Developer ID Application、Developer ID Installer 证书及公证凭据；安装器证书或密码缺失必须失败，不允许发布没有 PKG 的正式版。手动触发的开发构建仍可在缺少签名凭据时生成非正式产物，不创建 Release。macOS 打包脚本里的 stapler 调用一律经 `scripts/macos_stapler.sh` 的 `acecode_stapler`：退出码 68（连不上 Apple 票据服务）时原样重试，最多尝试 6 次、间隔 15 秒，其它错误照常立即失败。

调试符号使用 `dev_only.` 文件名前缀；避免方括号等会被 GitHub 改写的字符，使 `SHA256SUMS.txt` 中的文件名与下载名一致。

macOS 更新 ZIP 的运行时与资源只保存在 `ACECode.app` 中。根目录 `acecode` 是从已签名、公证应用的 `Contents/MacOS/acecode-cli` 复制的小型转发程序（上限 256 KiB），让旧版平铺 CLI 更新器仍可安装；它按自身真实路径执行应用内 daemon，资源从应用内解析。禁止再附带根目录 `share`、`channels` 或 `acecode-computer-use`。检查模型目录和种子时使用应用内路径，并验证转发程序与应用内副本一致。普通 macOS 手动便携包保留既有布局。

完整正式版同步到 aupdate 时，验证六类更新 ZIP 和两个 PKG 的版本、大小、哈希及公网下载。Linux 更新 ZIP 使用 `linux-x64-updater-v1`、`linux-arm64-updater-v1` manifest target。PKG 是独立手动下载项，不写入自动更新 manifest。

本地可运行 `python tests/scripts/verify_release_assets_test.py` 验证缺包、空包、重复包和错误版本的阻断逻辑；macOS CI 另验证签名、公证、安装器布局与打包脚本。

## 手机连接

每个正式包都带手机连接（桌面版侧栏的手机图标、各平台的 `acecode daemon pair`），`package.yml` 的两个构建任务都打开 `ACECODE_ENABLE_MOBILE_REMOTE`。

- 主机部分在私有仓库 `acecode-mobile`，用只读钥匙取，放在 Actions Secret `ACECODE_MOBILE_DEPLOY_KEY`。缺钥匙时流程第一步就失败，不会打出不带手机连接的包。钥匙由项目负责人在 `acecode-mobile` 里运行 `pwsh scripts/upload-signing.ps1 desktop` 上传或更换。
- 提交钉在 `package.yml` 的 `ACECODE_MOBILE_REVISION`。改了那边的 `host` 或 `core`，先推到 GitHub，再更新这一行，否则正式包用的还是旧的。
- 编完由 `scripts/verify_phone_support.sh` 到程序里核对，没编进去就停止。漏编时程序照常能跑，只是少了图标，不查发现不了。
- 在本机打的包（快速版本）不经过这个流程，配置时要自己加 `-DACECODE_ENABLE_MOBILE_REMOTE=ON`，打完用同一个脚本检查。

## 内部包

给自己人用、不发布的包在配置时加 `-DACECODE_VERSION_LABEL=inner`，程序里显示 `1.0.69+inner`，文件名也带 `inner`。
版本比较忽略「+」后面的部分，所以它与同号正式版算同一个版本；出了更高的正式版仍会提示更新，更新后就变回正式版。
正式发布不传这个选项，`package.yml` 与标签检查只看 `CMakeLists.txt` 里的数字版本。
要带手机连接时同样加 `-DACECODE_ENABLE_MOBILE_REMOTE=ON`。
用单独的新构建目录，不要借用正式打包的目录：标识会留在 CMake 缓存里带进下一次正式包。Windows 的旧构建目录还可能没记下头文件依赖，
改了头文件也不重编，程序会崩溃：`ninja -t deps` 里大片 `#deps 0` 就是这种情况，换新目录全量编译（正常只有几十个生成文件是 0）。
