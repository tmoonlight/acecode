# Proposal

## Why

幻灯片已经能在 ACECode 里批注、手动改、让 AI 改,Word 和 Excel 仍然只能看:选中内容的操作在代码里对这两种预览关着,文件里同事写的批注不显示,AI 也没有读写它们的工具,只能自己写脚本。安装包大小有严格限制,所以不能靠再带两个大引擎来补。

## What Changes

- 对话里新增读写 Word 和 Excel 的工具,只改指定的地方,没改的内容原样保留。
- Word / Excel 预览里选中文字或单元格,可以引用到聊天,或写一句要求发给 AI(「向 AI 提要求」)。
- 文件自带的批注可以查看、新建、回复、标为已解决、删除;AI 也能读写。Word 和 Excel 打开后看得到。
- Excel 预览可以改单元格的值、公式和常用格式,并显示原本看不到的底色、字体和边框。
- Word 预览可以按段落改字,改常用格式,新增和删除段落。
- 改了被公式引用的单元格后,能算的公式当场更新;算不了的不留旧数字,标明等 Excel 重算。
- 不增加新的引擎或 npm 运行时依赖,Windows x64 安装包的增量不超过 0.5 MB。

## Capabilities

### New Capabilities

- `office-document-tools`: 对话里读取和修改 Word / Excel 文件,以及所有修改共同遵守的存盘规则。
- `office-document-comments`: Word / Excel 文件自带批注的查看、新建、回复、解决和删除。
- `office-document-editing`: 在预览里手动修改 Excel 单元格和 Word 段落,包括公式结果、撤销和两边同时修改。
- `office-selection-requests`: 把 Word / Excel 预览里选中的内容连同要求发给 AI。

### Modified Capabilities

- `side-preview-rendering`: 新增表格预览显示单元格格式的要求。

## Impact

- **后台**:把幻灯片用的压缩包读写和 XML 定点修改抽成公用部分,供 PPT、Word、Excel 共用;新增 Word / Excel 的读取、修改、批注和公式计算。
- **对话工具**:新增 `docx_read`、`docx_edit`、`xlsx_read`、`xlsx_edit`,接入权限、写边界、确认框、检查点和三个入口(TUI、daemon、headless)。
- **接口**:新增 `/api/documents/*`,规则与 `/api/slides/*` 相同:只有桌面版、且文件在已登记的工作区里才能写。
- **页面**:`FilePreviewContent.jsx` 里的 Word 和表格预览改为可操作的组件;继续用 `docx-preview` 和 `x-data-spreadsheet`。
- **依赖**:不新增。
- **不受影响**:PPT 编辑器的行为;`.doc`、`.xls` 仍不支持。
