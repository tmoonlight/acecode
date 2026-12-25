# Spec Delta

## ADDED Requirements

### Requirement: Word 预览灰区支持键盘翻页
点击 Word 纸张左侧或右侧的灰区后，系统 SHALL 允许用户用 PageDown 和 PageUp 滚动当前文档。

#### Scenario: 从正文切换到灰区
- **WHEN** 用户点进多页文档的正文，再点击纸张任一侧的灰区
- **THEN** PageDown 向下滚动预览，PageUp 向上滚动预览，不进入段落编辑

### Requirement: 表格预览显示单元格格式
`.xlsx` 和 `.xlsm` 预览 SHALL 显示单元格的底色、文字颜色、粗体、斜体、下划线、对齐、边框和自动换行,以及行高。

#### Scenario: 带格式的表格
- **WHEN** 用户打开一份表头有底色和粗体、数据区有边框的 `.xlsx`
- **THEN** 预览里表头有相同的底色和粗体,数据区有边框

### Requirement: Word 和 Excel 文件变化后预览自动更新
已打开的 `.docx`、`.xlsx`、`.xlsm` 预览 SHALL 在文件被 AI、Office 或其它程序修改后自动换成新内容,不需要用户手动刷新。用户有输入了还没保存的内容时 SHALL 不自动更新,也不丢弃这些输入,并提示文件在别处改过。

#### Scenario: AI 改了打开着的文件
- **WHEN** 用户只是看着预览,没有输入内容,文件被 AI 修改
- **THEN** 预览自动换成新内容,当前工作表、选中的单元格、滚动位置和缩放不变

#### Scenario: 在 Office 里改完保存
- **WHEN** 用户在 Word 或 Excel 里修改并保存了预览中打开的文件
- **THEN** 预览自动换成新内容

#### Scenario: 用户正在输入
- **WHEN** 用户在单元格或段落里输入了还没保存的内容,文件被别处修改
- **THEN** 预览保持不动,输入的内容还在,并提示文件在别处改过

#### Scenario: 输入结束
- **WHEN** 上一种情况下用户保存或放弃了输入
- **THEN** 预览更新为包含别处修改的最新内容

#### Scenario: 文件正在写入
- **WHEN** 别的程序正在写文件,一时读不出完整内容
- **THEN** 预览保留原来的内容,写完后再更新,不显示错误
