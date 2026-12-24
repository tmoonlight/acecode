# Word 与 Excel

`.docx` / `.xlsx` / `.xlsm` 的读取和修改。做法与[幻灯片](slides.md)相同:后台直接改 XML,没改过的部件连压缩数据都原样搬过去,不把文件读成自己的模型再整份重新生成。

## 分工

| 部分 | 位置 | 负责 |
| --- | --- | --- |
| 包读写 | [src/adapters/ooxml/](../src/adapters/ooxml) | zip 包、按原文位置改 XML、整份替换、新旧文字对齐;PPT 也用它 |
| Word、Excel | [src/adapters/documents/](../src/adapters/documents) | `word_*` 读写段落,`sheet_*` 读写单元格,`formula*`、`calc_cells` 解析公式、找受影响的公式、计算结果,`document_check` 存盘前检查 |
| 入口 | [office_edits.hpp](../src/adapters/documents/office_edits.hpp) | `apply_document_edits`:页面和对话工具执行的是同一套指令 |
| 工具 | [documents_tool.cpp](../src/adapters/tool/documents_tool.cpp) | `docx_read` / `docx_edit` / `xlsx_read` / `xlsx_edit`,三个入口都有 |
| 存盘 | [office_document.cpp](../src/adapters/tool/office_document.cpp) | 文件锁、版本比对、检查点、整份替换;各格式只提供自己的检查 |
| 预览接口 | [routes_documents.cpp](../src/apps/web/routes/routes_documents.cpp) | `/api/documents/*`,见 [daemon-api.md](daemon-api.md) |
| 撤销历史 | [document_history.cpp](../src/apps/web/document_history.cpp) | 每次修改之前的整份内容,只在内存里 |
| 预览 | [web/src/components/documents/](../web/src/components/documents)、[web/src/lib/documents/](../web/src/lib/documents) | 画 Word 和表格、选中后的操作、编号、自动更新 |

## 包大小

上限:Windows x64 包因 Word / Excel 编辑增加的部分不超过 0.5 MB,`web/package.json` 不加依赖。

量法:同一套参数(`windows-x64-static`、MinSizeRel)打包,比 `acecode.exe` 与 `acecode-desktop.exe` 用 zlib 9 级压缩后的大小,以及 `web/dist` 里 js / css / html 用 gzip 9 级压缩后的总和。不与发布页上的安装包比,那里面还有别的变化。

| 时间点 | acecode.exe | acecode-desktop.exe | 两者合计 | 网页资源 |
| --- | --- | --- | --- | --- |
| 改动前(c69b709a) | 18,720,239 | 9,527,484 | 28,247,723 | 3,412,266 |
| AI 读写工具(7ae6dcbe) | 18,938,997 | 9,527,484 | 28,466,481(+218,758) | 未变 |
| 向 AI 提要求(8d65d137) | 18,949,753 | 9,527,484 | 28,477,237(+229,514) | 未量 |
| 文件自带批注(9cf58665) | 未分别记 | 未分别记 | +349,535(另有并入的定时任务改动 18,161,单独量过,不算在内) | 未量 |
| Excel 手动编辑(0222cbdd) | 未分别记 | 未分别记 | +370,909(同上) | 未量 |
| Word 手动编辑(dfca4a3a) | 未分别记 | 未分别记 | +373,040(同上) | 3,453,650(+41,384) |
| 公式计算(60e75a41) | 19,161,126 | 9,527,487 | +422,729(同上;这一组 +49,689) | 3,453,650(+41,384) |
| 去掉文件批注,加浮动条、「让 AI 改」和拖边线(2026-12-23) | 19,131,185 | 9,527,488 | +392,789(同上;这一行的 acecode.exe 已经嵌入新网页,不用再加网页那一列) | 3,455,645(+43,379) |
| Word 分页、行高、页眉页脚(2026-12-23) | 未量 | 未变 | 只改了网页 | 比上一次提交 +8,242(js / css / html 用 gzip 9 级) |
| Word 整体缩放、图片共用(2026-12-24) | 未量 | 未变 | 只改了网页 | 比上一次提交 +1,092(同上) |

合计 +392,789 字节,离上限还有 131,499。量网页用 `web/dist` 重新构建后的文件。

## 对话工具的规则

- 修改必须带 `revision`(读取结果里内容摘要的前 12 位)。文件变过就拒绝并要求重读:段落编号、单元格地址都可能已经指向别的内容。修改的结果里带新的版本号,接着改不用重读。
- 一批指令有一条做不了,整批不存,说明是第几条、为什么。
- 做不稳的一律拒绝并写明原因,不去猜:错的结果比没有结果更难发现。
- 权限与 `file_write` 同一张表(`is_office_edit_tool`),确认框逐条写明位置和新内容。加新指令时要在 `permissionToolPreview.js` 补名字(`documentActions.test.js` 守着)。

### Word

- **段落按先后从 1 编号**,包括空段落、表格和嵌套表格里的段落;文本框、页眉页脚、脚注里的不编号。一批指令里的编号都指修改之前的文件,插入、删除不会让后面的编号错位。
- **改文字只换不同的那几处**([text_align.cpp](../src/adapters/ooxml/text_align.cpp),PPT 也用它)。改成「从第一处不同换到最后一处不同」的话,一段里改两个地方,中间的粗体、链接、批注标记就全没了。
- 公式、脚注、图片、文本框在文字里显示成 `[[equation]]` 这样的记号,记号要留在原处,旁边的字可以随便改。
- 不能改的:有修订(还没接受或拒绝)的段落、目录这类自动生成的内容、带分节的段落、单元格里唯一的段落、设了「限制编辑」的文档。文档开着「修订」时照改,但提醒这次修改没有记成修订。
- 复制出来的段落去掉 `w14:paraId`,重号会让 Word 的批注串错地方。
- 没有标 `xml:space="preserve"` 的首尾空格不算内容,Word 和 Excel 都不显示;照原样留着的话,改一次就变成真的空格。

### Excel

- 值的类型由 JSON 决定:`"00123"` 是文字,`123` 是数字,`"2026-12-22"` 是日期,`=` 开头是公式。页面里人打的字走 `typed`,照 Excel 的习惯认。
- **改了一格,受影响的公式要么换成新结果,要么去掉结果**([formula_links.cpp](../src/adapters/documents/formula_links.cpp) 找出来,「公式计算」一节算),去掉的读出来是 `not calculated yet`,工作簿写上打开时全部重算。引用位置要算了才知道的(`INDIRECT`、`OFFSET`、外部工作簿、不认识的名称)一律算受影响:多算一条没有坏处,留一个过期的数字有。
- **共享公式只有第一格存着原文**,改掉那一格要把原文移交给下一格,否则 Excel 打开时这一串全部丢失。
- 表格的标题行和表格部件里的列名要同时改,对不上时 Excel 报文件损坏。
- 公式写进去之前先解析并核对工作表名、表格列名、参数个数:有语法错误的公式会让 Excel 打不开整个文件,不是只坏一格。新函数在文件里要带 `_xlfn.` 前缀,读写时自动换算。
- 拒绝写入的位置:合并区域里面的格子、数组公式的一部分、透视表、受保护的工作表。结果会铺开到多格的函数(`UNIQUE`、`SORT`、`FILTER`)暂不支持写入。
- 行高列宽用 `resize`(`C:D` 或 `3:5`),单位与 Excel 相同:列宽是字符数,行高是磅。
- 没有插入、删除整行整列的指令(要平移的不只是公式,还有图表、批注、条件格式等),要加一行时把下面的内容往下重写。
- 没写地址的行和单元格(有的导出程序省掉 `r`)按先后数位置,改动时补上。

### 公式计算

[formula_eval.cpp](../src/adapters/documents/formula_eval.cpp)(运算和函数)、[formula_rules.cpp](../src/adapters/documents/formula_rules.cpp)(Excel 的取舍规则)、[calc_cells.cpp](../src/adapters/documents/calc_cells.cpp)(按列读单元格)。

**原则:要么与 Excel 一样,要么不算。** 拿不准就抛 `Unsupported`,这一格和用到它的格子都显示「待重算」,由 Excel 打开时算。显示错的数字比不显示更糟,加函数或放宽规则之前先用 `office_formulas.py` 与真 Excel 逐条比。

- 支持:四则、乘方、百分号、比较、`&`,跨工作表引用、名称、表格列,以及 SUM、AVERAGE、COUNT、COUNTA、MIN、MAX、IF、IFERROR、AND、OR、NOT、ROUND、ROUNDUP、ROUNDDOWN、ABS、INT、MOD、SUMIF(S)、COUNTIF(S)、AVERAGEIF(S)、VLOOKUP、INDEX、MATCH、LEFT、RIGHT、MID、LEN、TRIM、CONCATENATE、DATE、YEAR、MONTH、DAY。
- 不算:别的函数、数组公式、内容本身是公式的名称、循环引用、每次都变的(TODAY、NOW、RAND)、用 1904 日期或「以显示的精度计算」的工作簿、打开了 Lotus 1-2-3 计算规则的工作表。
- 没走到的分支不影响结果:`IF(A1>0,B1,SUMPRODUCT(…))` 条件成立时照样算得出来。
- 与上次的结果一样的格子不动,一个字节都不改。
- 一次最多看约六千万个格子,到了就停,剩下的「待重算」。

照 Excel 实测(16.0,中国区域)写进去、容易想当然改错的规则:

- 比较大小先按十五位有效数字。公式**最后一步**是加减、外面没有括号,而结果小到只剩误差时归零:`=0.1+0.2-0.3` 是 0,`=(0.1+0.2-0.3)` 不是。SUM 的最后一个数同样处理,SUMIF 不处理。
- ROUND 系列和 INT 先取十五位再舍入。`0^0` 是 `#NUM!`。MOD 的商太大时是 `#NUM!`,上限附近不算。
- 文字当数字用时,只认普通的写法(`"12.5"`、`" 3 "`)。`"5%"`、`"1,234"`、`"1/2"`、`"12月22日"`、`"5 A"`(上午五点)Excel 也认,但随系统区域变,一律不算。
- COUNTIF、SUMIF 的条件 `5` 也匹配写成文字的 5;`"="` 只算真的空格子,`""` 连空文字也算。求和区域**只看左上角,大小照条件区域**,找受影响的公式时也要按这个大小找。
- VLOOKUP、MATCH 精确查找按完整的二进制值比,不按十五位;近似查找遇到没排好序的不算,结果取决于 Excel 从哪里开始找。
- 一个区域里有两种不同的错误时,先报哪个说不准,不算。
- 写 `=DATE(…)` 进常规格式的格子,显示的是日期序号,Excel 里手输时会顺带换成日期格式,这里不换。

### 存盘前的检查

只查与原文件不同的部件,原来就有的问题不拦。查 XML 能不能读、关系和内容类型、样式编号、单元格以段落结尾、表格列名、共享公式。

## 撤销

页面上的每次修改都能撤销和重做,历史在后台内存里,按文件记(30 步、合计 64 MB),切走页签回来仍可用,daemon 重启后清空。

- 文件没被别处改过:写回上一版的整份内容,字节完全相同。
- 别处改过:只把那次修改动过的几处换回去([document_revert.cpp](../src/adapters/documents/document_revert.cpp)),而且要求它们仍是改完的样子,否则说明不能撤销。**不要**改成整份写回,会把 AI 或别的程序的修改一起冲掉。
- 撤销之后跳到变了的格子,在别的工作表里就切过去。

## 选中之后的浮动条

Word 里选中文字、Excel 里拖选几格,旁边出现和幻灯片同一套的浮动条([DocumentFloatBar.jsx](../web/src/components/documents/DocumentFloatBar.jsx),壳是 `SlideFloat.jsx`):添加批注、字号、粗斜下划线、颜色、对齐,Excel 多一个填充颜色。只点一格不出现,会盖住旁边的格子。不能改的文件只有「添加批注」。

- **各种预览里发给 AI 的操作只有一个「添加批注」**(文字、网页、幻灯片、Word、Excel 的浮动条和右键菜单,2026-12-23 用户要求):文字选填,**写不写都一样编号**:输入框的卡片带编号,预览里是同一个编号的气泡加高亮,去掉卡片一起收起(用户 2026-12-23:「无内容的引用也要有箭头+内容高亮,逻辑一致」)。编号按文件排,同一个文件的源码、页面两种视图不重号。都只随消息发出,不写进文件。**不要**再拆成「引用」和「批注」两个按钮,也不要加「让 AI 改」「发到侧边对话」(`selectionAnnotationsArchitecture.test.js` 守着)。
- **批注气泡是一个整体**([annotationBubble.js](../web/src/lib/annotationBubble.js)):圆和尖角是同一条轮廓,指向哪里只靠转角度,编号另放、始终正着。落点由 `placeAnnotationBubble` 算,所有预览都用它;Word、Excel、PPT、网页的气泡和高亮由 `AnnotationMarks` 画。**不要**改回圆加另外贴上去的尖角,换个方向就画歪。
- 文件里原有的批注(Word、Excel 自己的那种)不显示、不能改,改别的内容时原样保留。做过一版读写,用户不需要,已删除。选中内容后直接交给模型改的「让 AI 改」也做过,已并入「添加批注」,前后台都删掉了。

## 在预览里改单元格

只有桌面版、工作区内、没有别的原因只读的文件能改(`editable`)。图表工作表和浏览器里解析出来的内容(后台读不了的工作簿)只能看。

- **选中格子时焦点一直在一个看不见的输入框里**(`SheetField`),打字就是改这一格,中文输入法照常组字。直接打字是替换,方向键换格子;双击或 F2 是编辑,方向键移动光标。Enter / Tab 保存并移动,Alt+Enter 换行,Esc 放弃,点别处就是改完了。
- **先显示后保存**([documentStore.js](../web/src/lib/documents/documentStore.js) 的 `apply`):存好以后后台只把动过的格子(含受影响的公式)随 `changes` 还回来,就地换上,不整份重读。对不上或太多时才重读。
- **保存时文件已在别处改过**:要改的格子没变,就在新内容上重做,两边的修改都在;变了就停下来问保留哪个。改格式不会盖掉内容,不问。
- **文件被 Office 占着**:每两秒再试,直到存上或用户放弃,改的内容一直看得见。
- 编辑时看到的字必须能原样读回来:日期给 `2026-12-22`,百分比给 `12.5%`,看起来像数字的文字前面加 `'`。没改过就不存。
- 从 Excel 粘贴来的一块是一次修改,撤销一次全部退回。只复制一格、选中好几格时每格都填。没有剪切。
- **Ctrl+Z 分两层**,与 Excel 相同:正在输入时一次丢掉打的字,Ctrl+Y 找得回来;没打字时退上一次修改,公式栏里也一样。
- **任意一格的边线都能拖**([useSheetResize.js](../web/src/components/documents/useSheetResize.js)),不只是表头。选中整列、整行时一起变。挪动不到两像素算点击,照样选中或打开格子;合并的格子里面没有边线;Esc 放弃。拖过的列不再自动放宽。不能改的文件和 CSV 也能拖,只改显示。
- 选中整列、整行时格式和清空写成 `C:C`、`3:3`,不只是眼前这些行。

**值和格式由后台给**([sheet_view.cpp](../src/adapters/documents/sheet_view.cpp)、[cell_looks.cpp](../src/adapters/documents/cell_looks.cpp)),页面按数字格式写成字([sheetView.js](../web/src/lib/documents/sheetView.js),用 SheetJS 的格式库)。与 Excel 不同的地方:

- Excel 里放不下的字会盖到右边的空格子上,控件不会,这样的列放宽到能看见(最多 300 像素)。
- 「套用表格格式」的底色、条件格式不画;中文大写数字的格式显示成阿拉伯数字。
- 数字格式的四舍五入按 Excel 的十五位有效数字来,格式库照二进制的值算会差一。

性能:5 万个非空单元格的工作簿(2026-12-22,开发机),第一次打开约 1.4 秒(大部分是后台读文件),再打开约 0.3 秒;改一格到存好并显示结果 0.54 到 0.59 秒。同一份里 15,000 条公式全部重算 0.04 秒。

## 在预览里改 Word

条件同单元格。点一下段落就能打字,不分「查看」和「编辑」([useWordEditing.js](../web/src/components/documents/useWordEditing.js)、[wordText.js](../web/src/lib/documents/wordText.js)、[wordEdits.js](../web/src/lib/documents/wordEdits.js))。

- **一次只有一段可以输入**(`contenteditable` 加在这一段上,不是整页)。Enter 分段,Shift+Enter 换行,段首 Backspace、段尾 Delete 与相邻段落合并,方向键走到头换到相邻段落,点别处就是改完了。粘贴只取文字,每行一段。
- **先核对再让改**(`matchParagraph`):画出来的内容要能与后台给的原文逐字对上,否则那一段点开只说明原因。对得上时图片、脚注、制表位这些记号标在画出来的元素上,读回来的就是带记号的原文,后台再按「只换不同的那几处」存,旁边的格式不动。
- 不能改的点开就写明原因:有修订、公式、自动填写或锁定的内容、页眉页脚和文本框、设了限制编辑、预览里显示不全。含图片或脚注的删除退回去,它们删掉就找不回来。
- **打字时不重画,停下来 0.3 秒后照文件重画一遍**(`REDRAW_MS`):编号、分页、目录这些只有整份重画才对。重画前后光标、选区、滚动位置、缩放和批注的编号都留在原处;输入法组字、按着鼠标时先等着。
- 在选中的文字里再按下鼠标拖,是重新选,不是拖走这段文字。
- **选中的文字按位置改格式**(`format` 带 `match` 和 `start`),同样的字在一段里出现两次也不会改错。没有选中时改整段。
- 保存时文件已在别处改过:用段落原来的文字找新的编号,这一段没变就在新内容上重做;变了就停下来问保留哪个。改格式不会盖掉文字,不问。
- 撤销分两层:正在打字时退的是这一段里的步骤,点到别处以后退的是整次修改(见「撤销」)。
- 右键菜单:段落能输入时本来会走输入框的菜单,`data-desktop-context-menu-editable` 让它照样委托给预览,「添加批注」才在;点菜单时焦点留在段落上,否则「粘贴」「剪切」会落空。

## 预览

- **同时读和写**:存盘是整份替换。读的一方碰上替换的那一瞬间会从头再找一遍文件(路径可能解析成 `book.xlsx~RF….TMP`);存盘碰上文件被占住,等 25 毫秒再试,最多 8 次,仍占着才报「被别的程序占用」。两秒一次的查版本号自己就会占住文件几毫秒,**不要**去掉这个重试。
- **自动更新**:看得见的时候每两秒问一次 `/api/documents/revision`,变了就换成新内容,滚动位置、缩放、工作表和选中的单元格不变。新内容先在页面外画好再整块换上;别的程序正写到一半时读不出来,旧内容留着,同一份内容连续三次读不了才报损坏。
- **有输入了还没保存的内容时不自动更新**,只显示「文件在别处改过」(`DocumentStore.drafting`)。正在写批注、单元格里打了字时都先等着;只是打开输入框、还没改,照样更新。
- **分页写法在画之前统一**([wordPages.js](../web/src/lib/documents/wordPages.js)):预览库只认段落里直接放着的第一个分页符,段前分页(直接设的、从上级样式继承的、表格第一格里的)、一段里的第二个分页符、修订里插入的都会漏掉,后面的内容接着上一页画;「连续」的分节反而被拆成两页。整理成「上一段末尾一个分页符」再交给它,页数和每段在第几页与真 Word 对过。升级 docx-preview 后跑 `wordPages.test.js` 和 `test-document-preview.mjs` 第 7 节。
- **自然排满的内容按页断开**([wordFlow.js](../web/src/lib/documents/wordFlow.js),用户 2026-12-23 要求):放进页面以后量出每一块、每一行在哪里,在该换页的地方撑开一段空白,后面垫一张张白纸。段落和表格**不切成两半**,仍是原来那一个元素,选中、批注、就地改字才不受影响。规则照 Word:一段两边至少各留两行,「与下段同页」「段中不分页」,标题行在下一页重复,高的一行单元格从中间断开。换内容以后从头再算一遍(280 页约 0.3 秒);缩放不影响断页。段落里撑开的那一段是个浮动元素:行尾仍是自动换行,两端对齐不受影响。
  - 每张纸的页眉页脚和页码在 [wordRunning.js](../web/src/lib/documents/wordRunning.js):没写页眉页脚的节沿用上一节的,页码按实际页数填(库写的是文件里存着的旧数字)。
  - 做不到的:脚注都排在最后一张;分栏的内容、比一页还高的图片不断开,那一页跟着变高;文本框和浮动图片照库的画法,位置可能与 Word 不同,前面的内容因此会差几行。
- **行高照 Word 算**([wordLines.js](../web/src/lib/documents/wordLines.js)):库把「单倍」当成字号的一倍,比 Word 挤三成,也就没法断准。规则是拿真 Word 量的:西文字体用字体自己的行高;中文字体是上下伸部乘 1.3;指定的中文字体没装时 Word 换成微软雅黑,是 1.716。有文档网格时取「倍数 × 网格」和「放得下字的整数格」里大的;表格里只有设置了 `adjustLineHeightInTable` 才对齐网格。「相同样式的段落间不加间距」也在这里补。
- 没写样式的段落在画之前写上「正文」样式名(`nameDefaultStyle`):库不这么认,改过正文字体的文档(脚本生成的基本都是)会按文档默认字体画。
- **改行高、断页或升级 docx-preview 后与真 Word 对照**:`tests/scripts/word_pages.py` 记下真 Word 的页数和每段页码,`web/scripts/compare-word-pages.mjs` 比对。2026-12-23 用 72 份比过:66 份页数一致,2,128 段里 1,998 段在同一页,其余只差一页。再跑 `web/scripts/test-word-pages.mjs`(真浏览器)。
- **缩放是把排好的页面整体放大缩小**([useWordZoom.js](../web/src/components/documents/useWordZoom.js)、[wordZoom.js](../web/src/lib/documents/wordZoom.js)):页面一直按原大排版,换一次比例不重新排版,每行的字、断页都不变。**不要**改回 CSS `zoom`:每滚一格整篇重排(30 页 60 毫秒,100 页 300 毫秒),而且比例一变每行放得下的字就不同,断页跟着变。
  - Ctrl+滚轮以鼠标指针为中心,菜单以画面中间为中心。滚轮一格一成,触控板双指缩放按幅度来。范围与 Word 相同,10% 到 500%。
  - **Chromium 里放在 `svg` 的 `foreignObject` 里变换,别的浏览器内核用普通元素**(`WORD_STAGE`)。普通元素带比例的变换会让字丢掉 ClearType,100% 缩放的屏幕上发虚;WebKit 画不对 `foreignObject` 里定了位的内容,而 macOS 本来就没有 ClearType。事件监听挂在它们里面的 `div` 上:SVG 元素有了焦点事件的监听就会自己抢焦点,按键到不了编辑器。
  - 页面放不下时从最左边开始,左半边才滚动得到;放得下就居中。横竖页混排的按最宽的一页适配。比纸还宽的表格画到纸边为止。
  - 没写纸张大小、页边距的文件按 Word 的默认值补上(`completeSections`)。
- **窗口或面板改了大小,停下来 0.3 秒后按新的大小调整一次缩放**(用户 2026-12-23 要求,拖动过程中不调整),还停在原来看着的地方。没自己缩放过的仍是一整张纸放得下;自己缩放过的只跟着宽度按比例变,看得见多宽的一截不变,所以原来没伸到窗口外面的,变窄以后也不会。
- **图片在内存里只有一份**([wordImages.js](../web/src/lib/documents/wordImages.js)):预览库每画一处就解压一次、占一个 blob 地址,从不释放,改几次字就多占几份。现在同一张图共用,重画时没变的接着用,换掉的内容由 `DocumentStore` 的 `release` 释放。往内容里加别的要释放的东西也走这里。
- 预览库会画出原文里没有的字(脚注序号)。后台给的副本在这些地方插了标记,数字数时跳过,批注的位置才对得上。
- 打开着的文件存在组件之外([openDocuments.js](../web/src/lib/openDocuments.js),幻灯片也用它),切走页签十分钟内回来不重读,停在原处。
- **Word 的段落编号只有后台一份**。后台给的是每段开头带编号书签的副本,预览库把书签画成带 id 的 span,页面照着记到段落上,自己不数。**不要**改成在页面上按先后数:文本框、页眉、脚注里也有段落,数着数着就错开。副本同时去掉表格里的内容控件外壳,预览库不认,里面的字会整格不见。
- 选中的内容带上位置和版本号发给 AI(`source.place`、`content_revision` 前 12 位),写法与 `docx_read` / `xlsx_read` 相同,AI 不用重读就能改。单元格引用写地址、公式和结果,不是只有文字。
- 编号只画当前版本的:文件变过以后原来的位置不可靠,编号收起。
- 表格控件(x-data-spreadsheet)自带的算式引擎一律关掉:它认得的函数很少,算出来的不可信。文件里没有结果的公式显示「待重算」,结果由后台算。它挂在 window 上的监听从不解绑,`sheetGrid.js` 创建时记下来、销毁时摘掉。

## 测试

- 单测:`tests/documents/`、`tests/tool/documents_tool_test.cpp`、`tests/ooxml/`。样例 `tests/fixtures/documents/` 由本机 Word、Excel 生成,已去掉个人信息。
- 预览:`pnpm test` 里的 `documents.test.js`、`wordZoom.test.js`;真浏览器 `web/scripts/test-document-preview.mjs`(批注 → 发送 → AI 修改 → 预览更新)和 `test-panel-window.mjs`;浮动条和不写文字的批注是 `test-document-float.mjs`,改单元格是 `test-sheet-editing.mjs`,撤销和拖边线是 `test-sheet-lines.mjs`,改段落是 `test-word-editing.mjs`(改存盘、重画、右键菜单后也要跑),分页和缩放是 `test-word-pages.mjs`。改了 Word 预览的画法,后两套再各跑一遍:`ACE_USER_AGENT` 写一个不含 Chrome 的(macOS 上的画法),`ACE_SCALE=1.5`(系统缩放 150%)。改段落编号或升级 docx-preview 后跑 `web/scripts/check-word-paragraphs.mjs <文件夹>`,逐段比对画出来的文字和后台的清单,并数出有多少段能就地改。
- **改这一块要用真 Word 和 Excel 打开存出的文件**,自己读得回来不算数。`ACE_DOCUMENTS_OUT=<目录>` 让单测把每个结果文件连同我们读到的内容留下,`ACE_DOCUMENTS_SAMPLES=<目录>` 用一批文件跑 `DocumentsWordSamples`、`DocumentsSheetSamples`。比对脚本 `tests/scripts/office_compare.py <目录> word|excel` 逐格、逐段核对公式和文字,坏文件会报打不开。单元格的格式用 `tests/scripts/office_looks.py` 与 Excel 逐格比对(先用 `ACE_DOCUMENTS_VIEWS=<目录>` 让 `DocumentsSheetViewSamples` 写出预览内容)。
- **改公式计算**:在 `tests/scripts/office_formulas.txt` 里加公式,用 `office_formulas.py` 让 Excel 算好存进 `formulas.xlsx`,单测 `DocumentsFormulaResults.MatchExcel` 逐条比。行首的 `?` 表示有意留给 Excel,没标的必须算出来。同一组的 `MatchStoredResultsInSampleWorkbooks` 用 `ACE_DOCUMENTS_SAMPLES=<目录>` 比一批工作簿里存着的结果,并列出算不了的是哪些函数。

| 日期 | 内容 | 结果 |
| --- | --- | --- |
| 2026-12-22 | 单测存出的文件(每种指令都有) | Word 16、Excel 16 全部能打开,文字、公式、数值一致,受影响的公式都已重算 |
| 2026-12-22 | 微软 Office 与 WPS 自带模板 117 份(其中 1 份工作表受保护),另有 python-docx、openpyxl、Open XML SDK 生成的 4 份,每份改十来处 | 能改的全部能打开,没有修复提示,内容一致 |
| 2026-12-22 | 预览的段落编号:Office、WPS 模板和 python-docx 生成的 62 份,2432 段 | 编号没有落错的,全部画得出来;20 段文字与清单不同(17 段带文本框,2 段带符号,1 段题注编号) |
| 2026-12-22 | 单元格的样子:Office、WPS 模板和 features.xlsx 里 361 种格式,主题色乘深浅 290 种 | 字体、颜色、底色、边线、对齐、行列隐藏全部一致(颜色差 4 级以内) |
| 2026-12-22 | 显示出来的字:同一批工作簿,加上 54 种常用数字格式 × 18 个值、Excel 的内置格式编号 | 除了超过 21 位的数、中文大写数字、`[>=100]` 这类条件遇到负数,全部一致 |
| 2026-12-22 | 就地改段落:同一批 Word 文件 61 份,没有锁住且有文字的 1955 段 | 1954 段对得上原文,可以改;1 段(开头是分页符)点开会说明原因 |
| 2026-12-22 | 每份 Word 样例改十来处、合并段落、按位置改格式之后,以及浏览器里改完的文件 | 50 份全部能打开,没有修复提示 |
| 2026-12-22 | 公式计算:挑选的 754 条,随机生成的 4516 条,Office 模板里的 9916 条 | 算出来的 635、3947、194 条与 Excel 全部一致,其余留给 Excel。模板里算不了的多数来自两份贷款表,它们的名称里写的又是公式 |
| 2026-12-22 | 单测、模板和随机公式的工作簿改完存出后,存进去的公式结果与 Excel 重算的比 | 65 份,没有不一致的 |
| 2026-12-23 | 单测存出的文件加上浏览器里拖过边线、让 AI 改过的 3 份 | Word 33、Excel 49 全部能打开;拖出来的列宽、行高与 Excel 读到的一致;文件里原有的批注都还在 |

没有验证过:LibreOffice 存出的 Word 文件、WPS 打开改过的文件、macOS 版 Office。
