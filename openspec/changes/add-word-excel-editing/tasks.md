# Tasks

单测一律写中文注释,说明触发场景和期望行为。新代码遵守分层、单文件行数和所有权检查。每组完成后更新 `docs/documents.md`,并量一次 Windows x64 包的增量。

## 1. 公用部分

- [x] 1.1 记录改动前同一提交打出的 Windows x64 包大小和前端资源压缩后总大小,写进 `docs/documents.md`,作为后面比较的基线
- [x] 1.2 新建 `ooxml` 模块,把包读写、XML 定点修改和整份替换从 slides 搬过去,不改行为;`check_layers`、`check_file_size` 和全部 `Slides*` 单测通过
- [x] 1.3 把存盘流程(加锁、比对版本、检查、检查点、替换)提成与格式无关的一份,PPT 改用它;`SlidesTool` 相关单测和 `test-slide-editor.mjs`、`test-slide-tools.mjs` 通过
- [x] 1.4 把段落文字对齐算法和拼 XML 的小工具搬到公用部分(读写 DrawingML / Word 元素的代码各写各的,不强行共用);`deck_text` 现有单测结果逐字节不变

## 2. AI 读写工具

- [x] 2.1 实现 Word 读取(段落编号、样式、表格位置、版本号、分段读取);单测覆盖表格、嵌套表格、内容控件、修订和空段落的编号
- [x] 2.2 实现 Word 修改(改文字、查找替换、插入、删除、格式、样式)和拒绝规则;单测证明没改的部件逐字节相同、做不了时整批不存
- [x] 2.3 实现 Excel 读取(工作表、区域、值、公式、数字格式、数据范围、版本号);单测覆盖共享字符串、单元格内文字、共享公式、两种日期系统和超大表
- [x] 2.4 实现 Excel 写单元格和格式,处理值的类型、共享公式首格、合并区域、表格标题行和 `calcChain`;单测覆盖每种情况,并按 design.md 第 6 条的清单证明其余部件逐字节不变
- [x] 2.5 找出受影响的公式,去掉旧结果并标明待重算,写上「打开时全部重算」;单测覆盖跨工作表、名称、表格列、`INDIRECT` 和外部工作簿,用本机 Excel 打开确认结果都已重算
- [x] 2.6 实现存盘前检查(关系、内容类型、样式索引);单测用故意弄坏的包证明会拒绝
- [x] 2.7 注册 `docx_read`、`docx_edit`、`xlsx_read`、`xlsx_edit` 到三个入口;单测守住四个工具的说明和参数合计不超过 8 KB
- [x] 2.8 接入权限与写边界:`permissions.hpp` 两处、`default_rules.cpp`、`tool_permission_gate.cpp`;单测证明 `.git` 内拒绝、写边界外拒绝、计划模式要确认
- [x] 2.9 接入确认框与展示:`confirm_question.cpp`、`permissionToolPreview.js`、`toolIcons.js`、`toolPresentation.js`、`transcriptProjection.js`;前端测试证明确认内容逐条写明位置和新内容
- [x] 2.10 接入提示与详情面板:`tool_executor.cpp`、`tool_preamble.cpp`、`text_file_errors.cpp`、`detail_panel_tool.cpp`、`detail_panel_context.cpp`;单测证明 `file_read` 打开这两种文件时会指向新工具
- [x] 2.11 用本机 Word 和 Excel 打开每种修改存出的文件,确认没有修复提示且内容正确;结果记进 `docs/documents.md`

## 3. 引用和批注

- [x] 3.1 新增 `/api/documents/*` 的读取、版本查询和预览副本接口,规则与 `/api/slides/*` 相同;接口测试覆盖鉴权、越界路径、不支持的类型和只读情况,并写进 `docs/daemon-api.md`
- [x] 3.2 Word 预览改用带段落编号的副本;与工具共用同一个计数函数;用 Word、WPS、python-docx 等不同来源的样例批量核对编号(本机没有 LibreOffice,没核对它);对不上的段落在就地编辑时只读,随 6.1 一起做
- [x] 3.3 打开 Word 选中文字的操作,引用带段落编号和原文;更新 `selectionChatContext.test.js` 里现有的断言
- [x] 3.4 表格预览按选中的单元格弹出相同操作,引用带工作表名、地址、值和公式;测试覆盖区域、整列截断和切换工作表
- [x] 3.5 实现批注:可连续批几处、预览里有编号、AI 改完自动收起;浏览器脚本用假模型走完「批两处 → 发送 → AI 修改 → 预览刷新」
- [x] 3.6 在拉出的面板窗口里验证引用和批注都能到主窗口的输入框;`test-panel-window.mjs` 增加这两种文件
- [x] 3.7 在 `DesktopContextMenu` 放行这两种预览的右键菜单,补 `i18n-en-overrides.mjs` 并重新生成目录;桌面版右键能看到操作,`pnpm test` 通过
- [x] 3.8 Word 和表格预览在文件变化后自动更新,位置不变;浏览器脚本覆盖 AI 修改、别的程序修改、写到一半和页签切回来

## 4. 撤销

- [x] 4.1 实现撤销重做(按文件存在组件之外、文件被别处改过时只退回自己改的几处);测试覆盖切页签后撤销、AI 改过别处后撤销、AI 改过同一处后撤销
- [x] 4.2 删除文件自带批注的读写(工具、接口、页面、单测、文档),文件里原有的批注原样保留

## 5. Excel 手动编辑

- [x] 5.1 表格预览合并后台给的格式、行高和公式原文;用带底色、边框、粗体的样例截图与 Excel 对照
- [x] 5.2 实现单元格输入、公式栏和多格粘贴,只提交改过的单元格;浏览器脚本证明保存后其它部件逐字节不变,工作表、选区和滚动位置不变
- [x] 5.3 显示「待重算」的单元格;浏览器脚本证明改动后预览里没有过期的结果
- [x] 5.4 实现格式修改(粗体、斜体、下划线、字号、颜色、底色、对齐、数字格式);存出的文件用 Excel 核对
- [x] 5.5 把撤销重做接到单元格编辑,实现两边同时修改和文件占用的处理,Word 编辑共用;浏览器脚本覆盖 Ctrl+Z、Ctrl+Y、Ctrl+Shift+Z、改不同处、改同一处和文件被占用
- [x] 5.6 测 5 万个非空单元格的文件,改一格到显示结果不超过 1 秒;结果记进 `docs/documents.md`
- [x] 5.7 有未保存的输入时不自动更新并提示,保存或放弃后更新,Word 编辑共用;浏览器脚本证明输入没有被冲掉

## 6. Word 手动编辑

- [x] 6.1 实现段落就地编辑:进入前核对原文,中文输入法组字期间不提交,Enter 分段,Shift+Enter 换行;浏览器脚本覆盖改字、分段和不能改的段落
- [x] 6.2 实现新增、删除段落和常用格式、样式修改;存出的文件用 Word 核对,没改到的文字格式不变
- [x] 6.3 保存后只刷新内容,保持滚动位置、缩放和批注的编号;浏览器脚本证明连续改三段不跳动

## 7. 公式计算

- [x] 7.1 实现 design.md 第 7 条列出的运算和函数;用本机 Excel 生成样例逐项比对,结果不一致的移出支持列表
- [x] 7.2 接到单元格编辑和 `xlsx_edit`:整条链能算就写回新结果,否则仍是待重算;测试覆盖能算、不能算、跨工作表和循环引用
- [x] 7.3 单独量这一组带来的包增量并记进 `docs/documents.md`;总增量会超过 0.5 MB 时先减少支持的函数

## 8. 整体验收

- [x] 8.1 对比 1.1 的基线,Windows x64 包增量不超过 0.5 MB,`web/package.json` 没有新增依赖
- [x] 8.2 用真实模型改 Word 和 Excel 各一次,最后用 Office 打开确认
- [x] 8.3 全部单测、`pnpm test`、五类静态检查和幻灯片浏览器脚本通过
- [x] 8.4 在 `CLAUDE.md` 加一行摘要和 `docs/documents.md` 的链接;`docs/documents.md` 写明没有验证过的平台和软件(WPS、macOS 版 Office)

## 9. 试用反馈

- [x] 9.1 Word 选中文字、Excel 拖选几格时出现与幻灯片相同的浮动条;`test-document-float.mjs` 覆盖改格式和添加批注
- [x] 9.2 所有预览统一叫「引用」和「批注」,去掉「发到侧边对话」;`selectionAnnotationsArchitecture.test.js` 守住叫法
- [x] 9.3 Excel 正在输入时 Ctrl+Z 一次丢掉打的字、Ctrl+Y 找回,撤销后跳到变了的格子;`test-sheet-lines.mjs` 覆盖
- [x] 9.4 Excel 任意一格的边线都能拖,行高列宽存进文件并能撤销;`test-sheet-lines.mjs` 覆盖,存出的文件用 Excel 打开核对
- [x] 9.5 「让 AI 改」「引用」「批注」合并成一个「添加批注」,文字选填,不写就是单纯引用;`/api/documents/edit-suggestion` 与 `/api/slides/edit-suggestion` 一起删除
- [x] 9.6 批注气泡改成一条整体轮廓,只转角度指向内容;表格栏的数字格式显示图标和类型名,字号带单位
- [x] 9.7 不写文字的引用也有编号、气泡和高亮,所有预览(含幻灯片、网页)走同一套;`test-html-annotations.mjs` 等浏览器脚本覆盖
- [x] 9.8 Word 预览按分页符、段前分页和分节换页,页数和每段的页码与真 Word 一致;`wordPages.test.js` 与 `test-document-preview.mjs` 覆盖
- [x] 9.9 Word 自然排满的内容按页断开,行高照 Word 计算,每张纸有自己的页眉页脚和页码;`compare-word-pages.mjs` 与真 Word 对照,`test-word-pages.mjs` 覆盖
- [x] 9.10 窗口或面板改了大小,停下来以后按新的大小调整一次;`test-word-pages.mjs` 覆盖
- [x] 9.11 点击 Word 纸张左右灰区后，PageDown 和 PageUp 能滚动当前预览，保留跨段选区快捷键。用 `test-word-pages.mjs` 验证。
