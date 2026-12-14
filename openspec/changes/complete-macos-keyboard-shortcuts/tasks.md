# Tasks

## 1. 平台键位

- [x] 1.1 统一平台默认值、分发、查找与录入校验，单测验证 Mac 键位、系统保留键、旧配置兼容和 Windows 回归。
- [x] 1.2 补齐快捷键目录、组合搜索与发送方式绑定，通过单测验证匹配、改键和恢复。

## 2. 操作提示与集成

- [x] 2.1 更新上下文确认与各操作的按键提示、中英文本及 Web 文档，运行下一步确认与提示测试。
- [x] 2.2 在完整设置页验证 Mac 录入、自动保存、重载、冲突和恢复及实际操作，运行 Windows 路径回归并记录实机覆盖范围。
- [x] 2.3 运行 pnpm test、pnpm build、OpenSpec 严格校验和差异检查并记录结果。
- [x] 2.4 在 Cmd 键名旁显示 ⌘ 符号，在完整设置页验证默认及自定义键帽、录入和搜索，并检查按钮及菜单提示。

## 验证记录

2026-12-14 在 Windows 上执行，浏览器脚本使用本地模拟的 daemon 与 WebSocket。

- `web` 下 `pnpm test`、`pnpm build`、`pnpm i18n:catalog`、`pnpm i18n:audit` 均成功。构建仍报告面板测试的 `:visible` 选择器生成的 CSS 警告，以及主包超过 2000 kB 的提醒。
- `node scripts/test-shortcut-editing.mjs` 验证 Windows。分别加 `--mac` 和 `--mac --webkit`，在 Chromium 与 WebKit 中注入 Mac 壳标记。完整设置页的 Command 搜索、保留键、冲突、自动保存、刷新、单项恢复均通过，验证了新建、项目栏、聚焦、查找和历史导航。
- `node scripts/test-next-step-shortcut.mjs` 验证推荐回复仅执行一次并保留草稿。`node scripts/test-preview-presentation.mjs` 验证演示往返、文件定位、保存、菜单按键提示和编辑内容保留。
- `node scripts/test-shortcuts-and-channels.mjs` 验证 Windows 默认键、输入法、终端转发、深度与停止、窄屏和英文搜索。
- `openspec validate complete-macos-keyboard-shortcuts --strict` 与 `git diff --check` 通过。

尚未在 macOS 实机验证原生 WKWebView、系统快捷键拦截及麦克风设备录音。
