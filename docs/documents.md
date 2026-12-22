# Word 与 Excel

`.docx` / `.xlsx` / `.xlsm` 的读取、修改和批注。做法与[幻灯片](slides.md)相同:后台直接改 XML,没改过的部件连压缩数据都原样搬过去,不把文件读成自己的模型再整份重新生成。

## 分工

| 部分 | 位置 | 负责 |
| --- | --- | --- |
| 包读写 | [src/adapters/ooxml/](../src/adapters/ooxml) | zip 包、按原文位置改 XML、整份替换、新旧文字对齐;PPT 也用它 |
| Word、Excel | [src/adapters/documents/](../src/adapters/documents) | `word_*` 读写段落,`sheet_*` 读写单元格,`formula*` 解析公式、找受影响的公式,`document_check` 存盘前检查 |
| 入口 | [office_edits.hpp](../src/adapters/documents/office_edits.hpp) | `apply_document_edits`:页面和对话工具执行的是同一套指令 |
| 工具 | [documents_tool.cpp](../src/adapters/tool/documents_tool.cpp) | `docx_read` / `docx_edit` / `xlsx_read` / `xlsx_edit`,三个入口都有 |
| 存盘 | [office_document.cpp](../src/adapters/tool/office_document.cpp) | 文件锁、版本比对、检查点、整份替换;各格式只提供自己的检查 |

## 包大小

上限:Windows x64 包因 Word / Excel 编辑增加的部分不超过 0.5 MB,`web/package.json` 不加依赖。

量法:同一套参数(`windows-x64-static`、MinSizeRel)打包,比 `acecode.exe` 与 `acecode-desktop.exe` 用 zlib 9 级压缩后的大小,以及 `web/dist` 里 js / css / html 用 gzip 9 级压缩后的总和。不与发布页上的安装包比,那里面还有别的变化。

| 时间点 | acecode.exe | acecode-desktop.exe | 两者合计 | 网页资源 |
| --- | --- | --- | --- | --- |
| 改动前(c69b709a) | 18,720,239 | 9,527,484 | 28,247,723 | 3,412,266 |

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
- **改了一格,受影响的公式结果都去掉**([formula_links.cpp](../src/adapters/documents/formula_links.cpp)),读出来是 `not calculated yet`,工作簿写上打开时全部重算。引用位置要算了才知道的(`INDIRECT`、`OFFSET`、外部工作簿、不认识的名称)一律算受影响:多算一条没有坏处,留一个过期的数字有。
- **共享公式只有第一格存着原文**,改掉那一格要把原文移交给下一格,否则 Excel 打开时这一串全部丢失。
- 表格的标题行和表格部件里的列名要同时改,对不上时 Excel 报文件损坏。
- 公式写进去之前先解析并核对工作表名、表格列名、参数个数:有语法错误的公式会让 Excel 打不开整个文件,不是只坏一格。新函数在文件里要带 `_xlfn.` 前缀,读写时自动换算。
- 拒绝写入的位置:合并区域里面的格子、数组公式的一部分、透视表、受保护的工作表。结果会铺开到多格的函数(`UNIQUE`、`SORT`、`FILTER`)暂不支持写入。
- 没写地址的行和单元格(有的导出程序省掉 `r`)按先后数位置,改动时补上。

### 存盘前的检查

只查与原文件不同的部件,原来就有的问题不拦。查 XML 能不能读、关系和内容类型、批注编号、样式编号、单元格以段落结尾、表格列名、共享公式。

## 测试

- 单测:`tests/documents/`、`tests/tool/documents_tool_test.cpp`、`tests/ooxml/`。样例 `tests/fixtures/documents/` 由本机 Word、Excel 生成,已去掉个人信息。
- **改这一块要用真 Word 和 Excel 打开存出的文件**,自己读得回来不算数。`ACE_DOCUMENTS_OUT=<目录>` 让单测把每个结果文件连同我们读到的内容留下,`ACE_DOCUMENTS_SAMPLES=<目录>` 用一批文件跑 `DocumentsWordSamples`、`DocumentsSheetSamples`。比对脚本 `tests/scripts/office_compare.py <目录> word|excel` 逐格、逐段核对公式和文字,坏文件会报打不开。

| 日期 | 内容 | 结果 |
| --- | --- | --- |
| 2026-12-22 | 单测存出的文件(每种指令都有) | Word 16、Excel 16 全部能打开,文字、公式、数值一致,受影响的公式都已重算 |
| 2026-12-22 | 微软 Office 与 WPS 自带模板 117 份(其中 1 份工作表受保护),另有 python-docx、openpyxl、Open XML SDK 生成的 4 份,每份改十来处 | 能改的全部能打开,没有修复提示,内容一致 |

没有验证过:WPS 打开改过的文件、macOS 版 Office。
