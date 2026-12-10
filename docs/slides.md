# 幻灯片

两个入口:文件详情里的编辑器,和对话里模型用的 `pptx_read` / `pptx_edit`。两边改的是同一个文件,存盘走同一段代码。

文件详情打开 `.pptx` 时是一个可以直接改的编辑器。只有桌面版、且文件在已登记的工作区里才能改,其它情况只读显示(与文本文件编辑同一条规矩)。

交互布局参考了 Codex 桌面版。读写的原则:**没改过的部件连压缩数据都原样搬过去,改过的页只换改动的那几处**,不把 PPT 读成自己的模型再整份重新生成,否则引擎不认识的内容(切换、动画、立体效果、分节)存一次就没了。

## 分工

| 部分 | 位置 | 负责 |
| --- | --- | --- |
| 引擎 | npm 包 `@betteroffice/pptx`(Apache-2.0,WebAssembly) | 解析、排版、画到画布、修改、撤销 |
| 逻辑 | [web/src/lib/slides/](../web/src/lib/slides) | 状态、自动保存、吸附、改字、AI 指令;纯函数加真引擎的单测 |
| 界面 | [web/src/components/slides/](../web/src/components/slides) | 画布、缩略图、浮动工具栏、属性栏 |
| 后台 | [src/adapters/slides/](../src/adapters/slides)、[routes_slides.cpp](../src/apps/web/routes/routes_slides.cpp) | 包读写、存盘前修补和检查、本机字体、把「让 AI 改」转给模型 |
| 存盘 | [slides_document.cpp](../src/adapters/tool/slides_document.cpp) | 文件锁、版本比对、修补检查、整份替换;编辑器和工具共用 |
| 对话工具 | [slides_tool.cpp](../src/adapters/tool/slides_tool.cpp)、`src/adapters/slides/deck_*.cpp` | 读 PPT、按指令改 PPT |

引擎只在打开 PPT 时加载(约 7 MB,压缩后 2.8 MB)。打包由 [slides-engine-vite.mjs](../web/scripts/slides-engine-vite.mjs) 处理:包里默认带的 CDN 字体、精简版引擎和后台 Worker 都挡掉,升级后代码形状变了构建直接失败。

## 打开与保存

- 对象存在组件之外([slideDocuments.js](../web/src/lib/slides/slideDocuments.js)):切页签、切会话、收起面板都会卸载界面,内容和撤销历史留着;不再显示时先存盘,最多留最近两份、十分钟。**不要**把内容放进页签状态(会话工作台写超额会被静默吞掉)。
- 停手 600 毫秒自动保存。页面把整份 pptx 交给 `PUT /api/slides/document`,带着打开时的版本号;磁盘上的内容对不上就回 409,页面停下来让用户选「用新的 / 保留我的」,**绝不覆盖**。
- 别处改了文件(对话里的 AI、PowerPoint):页面可见时每两秒问一次版本。没有自己的修改就直接换成新的并留在原来那页,有就提示冲突。查询发出后自己又存过的,那次答案作废,否则会把自己的保存当成别处的修改、丢掉撤销历史。
- PowerPoint 开着同一个文件时换不上去(423),显示占用并每 5 秒重试。

### 存盘前的修补和检查

引擎存出的文件有三种情况 PowerPoint 会拒绝打开(2026-12-10 用真 PowerPoint 逐种试了 27 种修改):

- 复制带图表的页、复制带 SmartArt 的页:两页指向同一份数据。后一页复制一份自己的,连同样式、配色和内嵌 Excel。
- 删掉带动画的形状:动画还指着它。只删那几步动画,整段都空了才去掉整段。

修补在 [pptx_check.cpp](../src/adapters/slides/pptx_check.cpp),后台统一做,页面和工具都不重复实现。之后再核对部件、关系、内容类型、动画目标,**比原文件多出新问题就拒绝保存**;原文件本来就有的毛病不拦。

改这一块必须用真 PowerPoint 打开存出的文件,自己渲染看不出损坏。

## 字体

- 排版只需要字宽和字符映射。后台从本机字体里去掉轮廓表再给引擎:一份中文字体从 15–20 MB 变成 0.2 MB,48 页的排版结果逐字节相同;页面内存从约 690 MB 降到约 175 MB(42 页带图的文件)。**不要**改回传整份字体。
- 画字由浏览器用系统里装好的同一份字体(`local()`)。系统没装的(Office 按需下载的云字体,如 Aptos)才把整份要过来。
- 引擎不认单独设置的中文字体(`a:ea`),中文缺字时走兜底字体。后台数出整份文件用得最多的中文字体当兜底;标题和正文中文字体不同的文件,次要的那种会画成主要的。西文字体自带中文字形时也兜不住。
- 一个能用的中文字体都没有的机器(精简的 Linux、安卓版带的小系统)上,`fullWidthFont.js` 现造一份只有字宽的字体兜底,字才不会叠在一起;画字仍由浏览器挑自己有的。
- 主题里的中文字体先看 `script="Hans"` 的映射,再看 `a:ea`,与 PowerPoint 实际表现一致。

## 改字

字由引擎画,一个看不见的输入框跟着光标走,只接键盘和输入法,所以换行和存盘后的样子一致。两个容易踩的地方:

- 引擎的文字长度把每段末尾的段落标记也算进去,光标能到的最后位置是去掉最后一个标记的长度(`storyText().length`)。
- 引擎不能跨段删除。跨段时用整段重写接口把首尾两段接起来(`planDelete`),它按内容对齐原段落,其余段的格式和缩进不变。

按键只在焦点落在编辑器里时才处理,不监听 window:任意可打印键都会触发改字,挂在外层会抢对话输入框的字。有选中内容时 Ctrl+K 是「让 AI 改」,其它时候仍是全局搜索。

## 让 AI 改

`POST /api/slides/edit-suggestion` 把当前页的内容和要求交给会话正在用的模型(没有会话用默认模型),不带工具。模型只回一段指令,页面解析成引擎的提议,用户看过前后对比点「保留」才生效,一次撤销就能退回。指令格式写在 [slide_edit_suggestion.cpp](../src/host/session_host/slide_edit_suggestion.cpp),页面的解析在 [aiEdit.js](../web/src/lib/slides/aiEdit.js),两处要一起改(`slidesArchitecture.test.js` 守着)。等待期间这一页增删过对象时整次作废,不按错位的编号去改。

右键「加入对话」把选中的对象(页码、文件里的形状编号、位置、文字)放进对话输入框。

## 对话里改 PPT

`pptx_read` 列出每页的对象:编号、种类、位置、文字,加上表格、图表数据、SmartArt 文字和备注。`pptx_edit` 执行一串指令,有一条不行就整批不存。两个工具三个入口都有(`register_session_builtin_tools`),不用先加载技能。

- **后台没有引擎,用 C++ 直接改 XML**。把引擎的 Rust 源码裁剪后编进来,压缩后也要 1.2 MB 左右,而且各平台的构建和离线依赖包都要多一套 Rust 工具链;C++ 版只用现有的包读写和检查。代价是没有排版:模型看到的是结构,不是画面,文字溢出、互相遮挡它发现不了。
- **对象用「页码 + `p:cNvPr` 的 id」指定**,与编辑器「加入对话」写出来的相同(`selectionContext.js`),「把这个改一下」才对得上。改其中一边要同时改另一边。
- **改字按段落对齐**(`deck_text.cpp`):没变的段落逐字节不动,改过的段落只换不同的那几个字,粗体、颜色、超链接留在原处;新加的段落沿用前一段的格式。行首的制表符个数是大纲级别。
- **做不稳的不做**:图表和 SmartArt 的内容、组合里单个对象的位置、表格的行列和尺寸,都报清楚原因。兼容写法(AlternateContent)里的对象有两份内容,只许删除。
- **命名空间前缀要在用到的地方有声明**:Open XML SDK 生成的文件把声明写在每个小元素上,往旁边加一个元素就缺,PowerPoint 整份打不开。写回时统一补(`declare_prefixes`),存盘检查也拦。改这一块后拿别的软件生成的 PPT 批量试(单测 `SlidesDeckSamples`,`ACE_SLIDES_DECKS=<目录>`),只用一份 PowerPoint 样例测不出来。
- 删页面、删对象时一起去掉只有它用到的部件,以及别的页跳到它的链接;复制页面时图表、SmartArt、备注各复制一份,批注不复制。
- 没有备注母版的文件(很多不是 PowerPoint 生成的)第一次写备注时补一个最简单的母版。
- 权限与 `file_write` 同一张表:默认要确认,自动放行,计划模式要确认,写边界照样管。确认框逐条写明第几页、做什么。写盘前存检查点,回退能逐字节还原。
- 不能从零新建 PPT,只改已有的文件;新建仍由模型写脚本生成,生成后可以接着用这两个工具改。

## 现在做不到的

- 显示:图表纵轴的自动起点恒为 0;文字透明度、立体效果、艺术字变形不画;SmartArt 的换行可能不同。文件里的这些内容都还在。
- 操作:复制粘贴形状、旋转、单独移动组合里的形状、裁剪图片、改图表数据、播放动画。前几项是引擎没有接口。
- 引擎是 2026 年 7 月才开始的项目,小版本会改接口,版本钉死在 `package.json`。

## 测试

- `pnpm test`:`slides/slideEditor.test.js` 在 Node 里跑真引擎。
- 单测 `Slides*`:包读写、修补、检查、字体、对话指令、工具。设 `ACE_SLIDES_OUT=<目录>` 时对话指令的用例把存出的文件留在那里。
- [web/scripts/test-slide-editor.mjs](../web/scripts/test-slide-editor.mjs):真浏览器加真 daemon,不在 pnpm test 里;加 `--keep=<目录>` 留下每一步存出的文件,拿去用 PowerPoint 打开。
- [web/scripts/test-slide-tools.mjs](../web/scripts/test-slide-tools.mjs):完整的 ACECode 页面里,假模型调工具改 PPT、编辑器跟着换、按检查点还原;`--embedded` 另外核对程序自带的引擎文件。
- 样例 `tests/fixtures/slides/features.pptx` 由 PowerPoint 生成,带动画、切换、SmartArt、组合、表格、图表和分节。
