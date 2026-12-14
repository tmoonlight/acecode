# ACECode Web UI

`acecode daemon` 前端 — React + Vite + Tailwind v4。

构建产物 `web/dist/` 由 cmake 通过 [`cmake/acecode_embed_assets.cmake`](../cmake/acecode_embed_assets.cmake) 嵌入到 `acecode_testable` / `acecode` 二进制,daemon 启动后自带前端、无外部 CDN 依赖。

## 开发流程

快速前端开发使用仓库启动器：

```bash
# Windows
scripts\dev_web.bat

# macOS / Linux
./scripts/dev_web.sh
```

它会复用当前工作树的开发 daemon，或用已有的当前工作树 `acecode` 可执行文件启动一个 daemon，然后在前台运行 Vite。浏览器打开 Vite 地址（默认 `http://127.0.0.1:5173`）才能看到热更新；`/api` 与 `/ws` 自动代理到该 daemon。现有 native 可执行文件和 `web/dist` 不会因前端修改而重建。

首次没有 compatible daemon 可执行文件时，交互式启动器会先显示 native 构建并请求确认；自动化调用必须明确传 `--build-daemon` 才允许构建。

直接运行 Vite 仍然可用：

```bash
cd web
pnpm install         # 一次性安装依赖(也可用 npm / bun)
pnpm dev             # 默认将 /api 与 /ws 代理到 127.0.0.1:28080
```

这种手动方式需要自行在另一个终端启动 `acecode daemon --foreground --port=28080`。若要验证嵌入 `acecode` 的生产静态资源而非热更新页面，使用 `scripts/dev_web.bat --embedded` 或 `./scripts/dev_web.sh --embedded`；该显式模式会重新构建 `web/dist` 和 native daemon。

## macOS 快捷键

按 `Cmd+/` 打开“设置 → 快捷键”。可搜索 `Cmd`、`Command` 和 `⌘`，也可直接输入 `⇧⌘T` 等组合。录入有效组合后立即生效，恢复默认只影响当前操作。

| 操作 | Windows / Linux | macOS 桌面版 |
| --- | --- | --- |
| 新建会话 | Ctrl+Alt+N | Cmd+N |
| 聚焦输入框 | Ctrl+Alt+I | Cmd+Option+I |
| 左侧项目栏 / 右侧面板 | Ctrl+Alt+B / Ctrl+Alt+E | Cmd+B / Cmd+Option+E |
| 后退 / 前进 | Ctrl+Shift+- / Ctrl+- | Cmd+[ / Cmd+] |
| 全局搜索 / 会话内查找 | Ctrl+K / Ctrl+F | Cmd+K / Cmd+F |
| 打开设置 / 快捷键 | Ctrl+, / Ctrl+/ | Cmd+, / Cmd+/ |
| 停止执行 / 录音 | Ctrl+Shift+. / Ctrl+D | Cmd+. / Cmd+D |
| 全屏演示 / 在文件列表展示 | Ctrl+F11 / Ctrl+[ | Ctrl+Cmd+F / Cmd+Option+[ |
| 重新打开关闭的标签页 | Ctrl+Shift+T | Cmd+Shift+T |
| 插话或排队 / 在分叉会话中发送 | Ctrl+Enter / Ctrl+Alt+Enter | Cmd+Enter / Cmd+Option+Enter |

Mac 浏览器中用 `Cmd+Option+N` 新建会话。控制台沿用 Ctrl+反引号，Cmd+反引号留给系统切换窗口。出现“下一步”卡片时，Cmd+Enter 优先确认首个建议，保留输入框草稿。

## 全屏热浪快捷键

在 Web 界面按 **Ctrl+O**，播放与 `demo/index.html` 中「测试完整动画」相同的一轮效果：彩边渐入、底部中央热浪、短暂停留、渐出关闭，默认约三秒。文字和弹窗一起轻微扭曲，输入焦点和草稿保持不变。

默认不运行，播放时再次触发不会叠加，结束后停止绘图并释放资源。页面隐藏时暂停；系统开启减少动态效果时，使用较短过渡和较轻形变。

## 生产构建

```bash
pnpm build           # 产出 web/dist/(被 .gitignore 忽略,需重新 build 才会出现)
```

产物结构:

```
web/dist/
├── index.html
└── assets/
    ├── index-XXXX.js     (~200 KB / gzip ~63 KB)
    └── index-XXXX.css    (~31 KB / gzip ~7 KB)
```

cmake configure 时会扫 `web/dist/` 并把这些文件 hex 编码写到 `${CMAKE_BINARY_DIR}/generated/static_assets_data.cpp`。**`web/dist/` 不存在时 cmake 会发警告并嵌入空 map(daemon 仍可启动,但 SPA 返回 404)** — 第一次 build 前必须 `pnpm build` 一次。

CI / release 流程在 cmake 之前先跑 `pnpm install && pnpm build`。

## 目录结构

```
web/
├── package.json           Vite + React + Tailwind v4 依赖
├── vite.config.js         Vite 配置(含 dev proxy 到 daemon)
├── index.html             Vite entry,`__VERSION__` 由 cmake 替换为 git short hash
├── src/
│   ├── main.jsx           React 入口
│   ├── App.jsx            顶层壳:鉴权 gate + 主壳 + 弹框层
│   ├── theme.jsx          ThemeContext(light / dark + persist + system fallback)
│   ├── lib/
│   │   ├── api.js         HTTP 客户端(沿用与 daemon API 协议)
│   │   ├── auth.js        token 持久化(URL ?token= → sessionStorage)
│   │   ├── connection.js  WebSocket + 指数退避重连 + last_seq 持久化
│   │   ├── markdown.js    markdown-it + highlight.js(12 lang)+ URL scheme 白名单
│   │   └── format.js      relativeTime / formatBytes / clsx 工具
│   ├── components/        18 个 React 组件(详见下方)
│   └── styles/globals.css Tailwind v4 入口 + CSS 变量驱动主题
└── dist/                  (generated, gitignored)
```

## 组件

| 组件 | 作用 |
|---|---|
| `App.jsx` | 鉴权 gate + 视图切换 + 跨会话交互状态 |
| `TopBar` | logo + 快捷工具(新对话/搜索) + 中央 single/grid4/grid9 pill + 主题切换 + 设置 |
| `Sidebar` | workspace 分组 + session 列表 + 底部 Skills/MCP tab |
| `ChatView` | 主聊天区(头部 + 消息流 + InputBar + StatusBar)+ 空态欢迎屏;单会话下持有中间预览详情面板状态 |
| `Message` | user 气泡 / assistant 头像+markdown / system 灰条;hover 浮出复制 + 分叉 actions |
| `ToolBlock` | 工具调用三态(进度 / summary chip / 失败折叠);file_edit/file_write 走 diff2html 渲染 hunks |
| `SidePanel` | 单会话视图右侧工作区面板,只保留 `更改` / `文件` 两 tab。`更改` 显示当前会话结构化 hunks 的紧凑文件列表,`文件` lazy 拉 `/api/files`;点击文件或更改行会打开中间预览详情面板 |
| `PreviewDetailsPanel` | 位于聊天区和 SidePanel 之间的多 tab 预览面板。文件 tab 拉 `/api/files/content` + hljs/Markdown/图片预览;会话更改 tab 复用当前会话 structured hunks 并只展开被点击文件。最大化时占满聊天工作区,右侧 SidePanel 保持可见 |
| `InputBar` | 自动撑高 textarea + Enter 发 + ↑/↓ 历史 + 提交按钮 + abort |
| `StatusBar` | 权限模式下拉 + 模型 tag + 轮次 + 分支 |
| `ModelPicker` | `/api/models` 下拉 + 切换 |
| `Modal` / `SlideOver` / `Toggle` | 共享 modal / 抽屉 / 开关 |
| `PermissionCard` | 消息流内的工具权限请求与临时决策结果 |
| `QuestionModal` | AskUserQuestion(多选/单选 + custom_text) |
| `SkillsPanel` | 右侧抽屉:skill 列表 + toggle + 查看正文 |
| `MCPPanel` | 右侧抽屉:JSON 编辑器 + 校验 + 保存 |
| `SettingsPage` | 全屏左右两栏:常规(权限/轮次/daemon)+ 外观(主题选卡) |
| `Grid4View` / `Grid9View` | 宫格视图 |
| `MiniSession` | 宫格里的迷你会话卡 |
| `ExpandedOverlay` | 点宫格展开为完整 ChatView |
| `TokenPrompt` | 远程访问 / loopback token 鉴权页 |
| `Toast` / `Toaster` | 全局 toast 系统 |

## 主题系统

Tailwind v4 + CSS 变量。`<html data-theme="light|dark">` 切主题,变量值在 `globals.css` 里定义,Tailwind 类名(`bg-bg` / `text-fg` / `bg-accent` / `border-border` / `bg-ok-bg` 等)通过 `@theme inline` 引用变量 — 切主题不重新生成 class,只换 var 值。

颜色变量:`bg / surface / surface-alt / surface-hi / border / border-soft / fg / fg-2 / fg-mute / accent / accent-bg / accent-soft / ok / ok-bg / ok-border / warn / warn-bg / danger / danger-bg / code-bg / code-fg / code-line`。

新增颜色:在 `globals.css` 的 `@theme inline` + `:root` + `[data-theme="dark"]` 三处都加。

## 操作快捷键提示

保存、提交、引用等操作已有快捷键时，将提示放进对应按钮，紧随动作名称，使用
`ace-action-shortcut-hint` 统一字号、间距和弱化样式，例如“保存　Ctrl + Enter”。
目标编辑、排队消息编辑、问答提交和批注引用共用此样式；不再在编辑区下方重复显示操作快捷键。
换行、导航和输入格式说明继续放在其输入区域。提示应与已有按键行为一致，不为没有快捷键的按钮添加提示。

## 协议

后端 API 协议见 [`docs/daemon-api.md`](../docs/daemon-api.md);WS envelope 见 `src/apps/web/`(C++ daemon 实现)。

## 依赖(运行时)

`pnpm add` 进 `package.json` `dependencies` 的:

| 包 | 版本 | 用途 |
|---|---|---|
| `react` / `react-dom` | ^18.3.1 | UI |
| `markdown-it` | ^14 | GFM markdown 渲染(表格/任务清单/嵌套 list) |
| `markdown-it-cjk-friendly` | 3.0.0 | 兼容中日韩标点相邻的强调，如 `**建议：**共享`；完整、行内与流式分块渲染共用 |
| `markdown-it-task-lists` | ^2 | task list 渲染 plugin |
| `highlight.js` | ^11 | 代码高亮(core + 12 种语言:c/cpp/js/ts/python/bash/json/diff/markdown/rust/go/yaml) |
| `diff2html` | ^3.4 | file_edit / file_write 工具的 hunks → 着色 diff |

bundle 体积 ~461KB(gzip ~156KB)。嵌入二进制约 +600KB(hex 编码 2x)。

## 历史

本项目 v1 是原生 ES Modules + Custom Elements + Bootstrap,单点 11 个 `<ace-*>` 元素 + 手写 `style.css`。重构 PR 把全部前端换成 React + Vite + Tailwind v4,保留 `lib/api.js` / `lib/auth.js` / `lib/connection.js` 的协议层不变,daemon 端 0 改动。后续 `enhance-webui-chat-rendering` 把 `lib/markdown.js` 从手写极简版升级到 markdown-it 管线,Message 加 hover copy/fork actions,ToolBlock 引入 diff2html 渲染 hunks。再后 `add-webui-side-panel` 在单会话视图右侧加固定 280px 的 SidePanel(文件 / 变更 / 预览 三 tab),后端新增 `GET /api/files` + `GET /api/files/content` 两个端点(`src/base/workspace/files_handler.{hpp,cpp}` 纯函数 + 17 个 unit test),前端抽 `lib/diff.js` / `lib/lang.js` / `lib/sessionChanges.js` 三个共用模块。当前 SidePanel 已拆成右侧 `更改` / `文件` 导航面板和中间 `PreviewDetailsPanel`:文件 tab 按 workspace/cwd 保留,会话更改 tab 按 session id 保留,关闭整个预览面板会清掉当前可见 tab 集。
