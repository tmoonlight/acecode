# 幻灯片

两个入口:文件详情里的编辑器,和对话里模型用的 `pptx_read` / `pptx_edit`。两边改的是同一个文件,存盘走同一段代码。

新建有三种:详情面板新标签页的「幻灯片」卡片(在项目目录里建一份「演示文稿.pptx」并打开,右边箭头选外观)、让模型从零做一份(`pptx_edit` 的 `create`)、打开已有的文件。

文件详情打开 `.pptx` 时是一个可以直接改的编辑器。只有桌面版、且文件在已登记的工作区里才能改,其它情况只读显示(与文本文件编辑同一条规矩)。

交互布局参考了 Codex 桌面版。读写的原则:**没改过的部件连压缩数据都原样搬过去,改过的页只换改动的那几处**,不把 PPT 读成自己的模型再整份重新生成,否则引擎不认识的内容(切换、动画、立体效果、分节)存一次就没了。

## 分工

| 部分 | 位置 | 负责 |
| --- | --- | --- |
| 引擎 | npm 包 `@betteroffice/pptx`(Apache-2.0,WebAssembly) | 解析、排版、画到画布、多数修改、撤销 |
| 逻辑 | [web/src/lib/slides/](../web/src/lib/slides) | 状态、自动保存、吸附、改字、AI 指令;纯函数加真引擎的单测 |
| 界面 | [web/src/components/slides/](../web/src/components/slides) | 画布、缩略图、浮动工具栏、属性栏 |
| 后台 | [src/adapters/slides/](../src/adapters/slides)、[routes_slides.cpp](../src/apps/web/routes/routes_slides.cpp) | 包读写、存盘前修补和检查、引擎做不了的修改、合并、本机字体、把「让 AI 改」转给模型 |
| 存盘 | [slides_document.cpp](../src/adapters/tool/slides_document.cpp) | 文件锁、版本比对、修补检查、整份替换;编辑器和工具共用 |
| 修改指令 | `src/adapters/slides/deck_edit.cpp` 分发,`edit_*.cpp` 各做一类 | 编辑器和对话工具共用的 26 种修改 |
| 对话工具 | [slides_tool.cpp](../src/adapters/tool/slides_tool.cpp) | 读 PPT、按指令改 PPT、从零新建 |

引擎只在打开 PPT 时加载(约 7 MB,压缩后 2.8 MB)。打包由 [slides-engine-vite.mjs](../web/scripts/slides-engine-vite.mjs) 处理:包里默认带的 CDN 字体、精简版引擎和后台 Worker 都挡掉,升级后代码形状变了构建直接失败。

## 两条修改的路

- **引擎做得了的在页面里做**:打字、样式、拖动缩放、对齐、填充边框、层级、插入文本框 / 形状 / 图片、表格增删行列、页面复制 / 删除 / 排序、备注。当场生效,进引擎自己的撤销栈。
- **引擎没有接口的交给后台**:旋转和翻转、裁剪和替换图片、组合 / 取消组合 / 单独动组合里的成员、复制粘贴形状、插入表格和图表、改图表数据、主题 / 背景 / 版式、按版式新建页面([actions.js](../web/src/lib/slides/actions.js))。编辑器先把手上的改动存好,再带着版本号把指令交给 `POST /api/slides/edit`(与 `pptx_edit` 同一套),存完重新读,回到原来那页并选中新加的对象。松手到改好之间,被拖的对象单独画一层留在原处,不闪回。
- 新加的页和对象在引擎内存里没有文件编号(`sourceId` 是 0),存盘时才分到。凡是要发给后台或写给模型的编号一律经 `store.sourceOf(id)` 取,**不要**直接用 `sourceId`。
- 等后台时(`busy`)不接受别的修改,但按钮不变灰:变灰的按钮会丢掉键盘焦点,接下来的快捷键就到不了编辑器。
- 复制粘贴:复制那一刻的整份内容留在页面里,粘贴时一起交给后台(`POST /api/slides/paste`),所以剪掉之后、改过之后、换到另一份 PPT 里都能贴。跨文件时图表、SmartArt、图片跟着搬,跳到原文件某一页的链接去掉。系统剪贴板里只放一个记号;剪贴板里是图片或文字时插入图片 / 文本框。

## 打开与保存

- 对象存在组件之外([slideDocuments.js](../web/src/lib/slides/slideDocuments.js)):切页签、切会话、收起面板都会卸载界面,内容和撤销历史留着;不再显示时先存盘,最多留最近两份、十分钟。**不要**把内容放进页签状态(会话工作台写超额会被静默吞掉)。
- 停手 600 毫秒自动保存。页面把整份 pptx 交给 `PUT /api/slides/document`,带着打开时的版本号;磁盘上的内容对不上就回 409,**绝不覆盖**。
- **两边同时改会合并**(`POST /api/slides/merge`,[deck_merge.cpp](../src/adapters/slides/deck_merge.cpp)):拿「分开之前、我的、现在磁盘上的」三份比,不同部件各取改过的那份,同一页里按对象取;用户正在打字时 AI 改了别处,合好后光标还在原处。改了同一个对象、都增删了页面、都往同一页加了图片才停下来让用户选「用新的 / 保留我的」。
- 别处改了文件(对话里的 AI、PowerPoint):页面可见时每两秒问一次版本,没有自己的修改就直接换成新的,留在原来那页、保持选中和光标。正在拖动或组字时先不换。换过之后底部说明哪几页刚被改,可以看修改前后、一键退回;自己接着改就自动收起。查询发出后自己又存过的,那次答案作废,否则会把自己的保存当成别处的修改。
- 整份换内容时(别处改的、交给后台做的),换之前的那一份连同它自己的撤销历史留着(最多 30 版、共 64 MB):当前这份的撤销到头之后接着退回上一版,重做再换回来。网页里没有别的地方能撤掉对话对 PPT 的修改,**不要**去掉它。只有最近两版留着引擎对象,更早的只留文件内容、退回时重新打开,它们各自的撤销历史只剩「撤到头」的样子:一个引擎对象占的内存是文件的十几倍,WebAssembly 的内存又只涨不落。即便这样,大文件连着交给后台改很多次,页面内存仍会涨(15 MB 的文件改 30 次约 1.2 GB,1 MB 的约 0.45 GB)。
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

## 放映

工具栏的放映按钮和 Shift+F5 从当前页放,F5 从头放;缩略图右键可以从那一页放。放映期间不换内容、不产生修改。**先盖住屏幕、要全屏,再存盘、读动画**:浏览器只在单击之后的一小会儿里答应全屏,存得慢就要不到了。

- **动画照文件里写的算,不按效果名字一个个做**。PowerPoint 的每种效果在文件里都是几条「某个属性怎么变」(位置算式、大小、旋转、遮罩、动作路径);后台 [deck_playback.cpp](../src/adapters/slides/deck_playback.cpp) 原样读出来(`GET /api/slides/playback`),网页 [playback.js](../web/src/lib/slides/playback.js) 给定「第几步、过了多久」算出每个对象的样子。认不出的遮罩按淡入淡出,**播完一定在该在的地方**,不会有对象一直不出来。
- 画面拆层([showPainter.js](../web/src/lib/slides/showPainter.js)):不动的内容合成一层,会动的对象或段落各一层,先画好再逐帧拼。进度控制在 [showPlayer.js](../web/src/lib/slides/showPlayer.js),时钟由外面给,单测不等真实时间;下一页没画好时表停住,不吞掉切换。
- 放映期间在 window 的捕获阶段收下全部按键,不往外传,底下的输入框和快捷键都没有反应。
- 演讲者视图:当前页、再按一下会看到什么、备注、计时。「观众窗口」是同一个应用的另一个页面(地址带 `ace_show=1`),自己打开文件自己画,只从演讲者窗口拿进度([showChannel.js](../web/src/lib/slides/showChannel.js));接了第二块屏幕时开在那边(要浏览器给「窗口管理」权限,桌面版对自己的页面直接放行;没有第二块屏幕实测过)。两边靠浏览器的锁知道对方还在不在,**不要**改成定时问答:窗口被挡住时定时器会慢到一分钟一次,会把好好的放映关掉。
- **真全屏要桌面壳配合**:网页要求全屏时 WebView2 只铺满控件所在的窗口,[window_fullscreen_win.cpp](../src/apps/desktop/window_fullscreen_win.cpp) 让窗口去掉边框盖住整块屏幕,退出时恢复(最大化的仍是最大化)。macOS 交给网页控件自己全屏,没在 Mac 上验证过。
- 不放:声音、视频、点某个对象才触发的动画(那些对象一直显示)、页面里的链接。立体的切换(棋盘、百叶窗的翻转版本、涡流之类)用平面的或淡出代替。

对照基准是 PowerPoint 自己:样例的时间轴与 PowerPoint 报出来的逐条相同(`SlidesPlayback` 单测);28 种进入 / 强调 / 路径 / 退出效果和 14 种切换与 PowerPoint 导出的视频逐帧看过。改这一块后用 `Presentation.CreateVideo` 再导一份比。

## 让 AI 改

`POST /api/slides/edit-suggestion` 把当前页的内容和要求交给会话正在用的模型(没有会话用默认模型),不带工具。模型只回一段指令,页面解析成引擎的提议,用户看过前后对比点「保留」才生效,一次撤销就能退回。指令格式写在 [slide_edit_suggestion.cpp](../src/host/session_host/slide_edit_suggestion.cpp),页面的解析在 [aiEdit.js](../web/src/lib/slides/aiEdit.js),两处要一起改(`slidesArchitecture.test.js` 守着)。等待期间这一页增删过对象时整次作废,不按错位的编号去改。一次改了几处时可以逐条取舍,画面跟着变。

右键「加入对话」把选中的对象(页码、文件里的形状编号、位置、文字)放进对话输入框。「批注」是加上一句要求再放进去,画布上留一个编号;可以连着批好几处一起发,AI 改过文件后编号自动收起。

## 对话里改 PPT

`pptx_read` 列出每页的对象:编号、种类、位置、文字,加上表格、图表数据、SmartArt 文字和备注。`pptx_edit` 执行一串指令,有一条不行就整批不存。两个工具三个入口都有(`register_session_builtin_tools`),不用先加载技能。

- **后台没有引擎,用 C++ 直接改 XML**。把引擎的 Rust 源码裁剪后编进来,压缩后也要 1.2 MB 左右,而且各平台的构建和离线依赖包都要多一套 Rust 工具链;C++ 版只用现有的包读写和检查。代价是没有排版:模型看到的是结构,不是画面,文字溢出、互相遮挡它发现不了。
- **对象用「页码 + `p:cNvPr` 的 id」指定**,与编辑器「加入对话」写出来的相同(`selectionContext.js`),「把这个改一下」才对得上。改其中一边要同时改另一边。
- **改字按段落对齐**(`deck_text.cpp`):没变的段落逐字节不动,改过的段落只换不同的那几个字,粗体、颜色、超链接留在原处;新加的段落沿用前一段的格式。行首的制表符个数是大纲级别。
- **做不稳的不做**,报清楚原因:SmartArt 的内容、散点图和组合图、数据表里有公式或多张表的图表、有合并单元格的表格增删行列、旋转过的组合拆开。兼容写法(AlternateContent)里的对象有两份内容,只许删除和整个复制。
- **图表有两份数据**:图表部件里的缓存和内嵌的 Excel,`chart_parts.cpp` 一起写,两份对不上时 PowerPoint 一点「编辑数据」图就变了。
- 改完估一下文字装不装得下([deck_fit.cpp](../src/adapters/slides/deck_fit.cpp)),装不下在结果里写一行 Warning 给模型。只按字数和字号估,不是排版。
- 没说版式的新页面跟着前一页,前一页是封面就用母版里排在它后面的版式。
- **命名空间前缀要在用到的地方有声明**:Open XML SDK 生成的文件把声明写在每个小元素上,往旁边加一个元素就缺,PowerPoint 整份打不开。写回时统一补(`declare_prefixes`),存盘检查也拦。改这一块后拿别的软件生成的 PPT 批量试(单测 `SlidesDeckSamples`,`ACE_SLIDES_DECKS=<目录>`),只用一份 PowerPoint 样例测不出来。
- 删页面、删对象时一起去掉只有它用到的部件,以及别的页跳到它的链接;复制页面时图表、SmartArt、备注各复制一份,批注不复制。
- 没有备注母版的文件(很多不是 PowerPoint 生成的)第一次写备注时补一个最简单的母版。
- 权限与 `file_write` 同一张表:默认要确认,自动放行,计划模式要确认,写边界照样管。确认框逐条写明第几页、做什么。写盘前存检查点,回退能逐字节还原。
- **从零新建**(`create` 给外观名):先在内存里做好整份再落盘,文件已存在就拒绝,失败不留半成品。空白文件由 [deck_template.cpp](../src/adapters/slides/deck_template.cpp) 现写:六种外观、十个版式,不带模板文件;外观名和配色与网页的 `themes.js` 一致(`slidesArchitecture.test.js` 守着)。新文件进会话的「产物」,按检查点还原会删掉它。
- 一轮里改过 PPT 时,「本轮改动」只记它改过、不逐行比较(`file_checkpoint_store.cpp`):二进制硬比出来的内容写不进会话记录,会连累同一轮的其它文件。

## 现在做不到的

- 显示:图表纵轴的自动起点恒为 0;文字透明度、立体效果、艺术字变形不画;SmartArt 的换行可能不同。文件里的这些内容都还在。
- 操作:改 SmartArt 内容、合并单元格、渐变和图片填充、图表的标题与配色、添加动画。
- 交给后台的修改要先存盘,文件被 PowerPoint 占着时做不了(页面里的修改照常,等它放开再存)。
- 引擎是 2026 年 7 月才开始的项目,小版本会改接口,版本钉死在 `package.json`。

## 测试

- `pnpm test`:`slides/slideEditor.test.js`、`slideActions.test.js` 在 Node 里跑真引擎;`playback.test.js` 是放映的纯计算。
- 单测 `Slides*`:包读写、修补、检查、字体、对话指令、工具。设 `ACE_SLIDES_OUT=<目录>` 时对话指令的用例把存出的文件留在那里。
- [web/scripts/test-slide-editor.mjs](../web/scripts/test-slide-editor.mjs):真浏览器加真 daemon,不在 pnpm test 里;加 `--keep=<目录>` 留下每一步存出的文件,拿去用 PowerPoint 打开。
- [web/scripts/test-slide-design.mjs](../web/scripts/test-slide-design.mjs):同上,测表格、图表、裁剪、旋转、组合、粘贴、外观、批注、前后对比、逐条取舍。
- [web/scripts/test-slide-show.mjs](../web/scripts/test-slide-show.mjs):放映、演讲者视图、观众窗口。
- [web/scripts/test-slide-show-desktop.mjs](../web/scripts/test-slide-show-desktop.mjs):在正式的桌面窗口宿主里放映,核对真全屏(Windows,要先编 `window_fullscreen_smoke`)。
- [web/scripts/test-slide-tools.mjs](../web/scripts/test-slide-tools.mjs):完整的 ACECode 页面里,假模型调工具改 PPT 和从零新建、编辑器跟着换、按检查点还原、「幻灯片」卡片;`--embedded` 另外核对程序自带的引擎文件。
- 样例 `tests/fixtures/slides/playback.pptx` 由 PowerPoint 生成,`playback.json` 是它报出来的时间轴。
- 样例 `tests/fixtures/slides/features.pptx` 由 PowerPoint 生成,带动画、切换、SmartArt、组合、表格、图表和分节。
