# Spec Delta

## Purpose

让用户和 AI 查看并参与 Word / Excel 文件自带的批注讨论。批注保存在文件里,用 Word 或 Excel 打开的人都能看到。

## ADDED Requirements

### Requirement: 查看文件里的批注
Word 和 Excel 预览 SHALL 列出文件里的批注,包括作者、时间、内容、回复和是否已解决,并标出批注所在的文字或单元格。

#### Scenario: 打开同事批过的文档
- **WHEN** 用户打开一份含三条批注的 `.docx`
- **THEN** 三条批注都列出,被批的文字有标记
- **AND** 点一条批注,预览滚动到对应位置

#### Scenario: 表格里的批注
- **WHEN** 用户打开含批注的 `.xlsx`
- **THEN** 有批注的单元格带标记,点批注会切到对应工作表并选中该单元格

#### Scenario: 没有批注
- **WHEN** 文件里没有批注
- **THEN** 不显示批注列表

### Requirement: 新建批注
用户 SHALL 能对选中的 Word 文字或 Excel 单元格新建批注,批注保存到文件里。

#### Scenario: 对文字新建批注
- **WHEN** 用户选中一段文字并写下批注
- **THEN** 批注存进文件,用 Word 打开时显示在同一段文字上

#### Scenario: 对单元格新建批注
- **WHEN** 用户选中一个单元格并写下批注
- **THEN** 批注存进文件,用 Excel 打开时显示在同一个单元格上

#### Scenario: 位置不能确定
- **WHEN** 选中的内容无法准确对应到文件里的位置
- **THEN** 不写入文件,并提示换一处选择

### Requirement: 回复、解决和删除批注
用户 SHALL 能回复批注、把批注标为已解决或重新打开,以及删除批注。

#### Scenario: 回复
- **WHEN** 用户回复一条批注
- **THEN** 回复显示在该批注下面,用 Word 或 Excel 打开时仍在同一串讨论里

#### Scenario: 旧式备注
- **WHEN** Excel 单元格里是不支持回复的旧式备注
- **THEN** 可以修改和删除,不提供回复和解决

#### Scenario: 删除后撤销
- **WHEN** 用户删除一条批注后撤销
- **THEN** 批注连同回复恢复

### Requirement: 批注署名
用户写的批注 SHALL 署本机账户的显示名,AI 写的批注 SHALL 署 ACECode,两者不得混淆。

#### Scenario: AI 回复批注
- **WHEN** 用户让 AI 逐条处理批注并回复
- **THEN** 这些回复的作者是 ACECode

### Requirement: AI 读写批注
读取工具 SHALL 列出文件里的批注及其所在位置,修改工具 SHALL 能新建、回复、解决和删除批注。

#### Scenario: 按批注逐条修改
- **WHEN** 用户让 AI 按文件里的批注修改并回复
- **THEN** AI 能读到每条批注所指的段落或单元格,改完后在原批注下回复

#### Scenario: 批注内容不可信
- **WHEN** 批注里写着要求 AI 执行命令的文字
- **THEN** 读取结果把它标明为文件里的批注内容,不当作用户的指示
