# Spec Delta

## ADDED Requirements

### Requirement: 表格预览显示单元格格式
`.xlsx` 和 `.xlsm` 预览 SHALL 显示单元格的底色、文字颜色、粗体、斜体、下划线、对齐、边框和自动换行,以及行高。

#### Scenario: 带格式的表格
- **WHEN** 用户打开一份表头有底色和粗体、数据区有边框的 `.xlsx`
- **THEN** 预览里表头有相同的底色和粗体,数据区有边框

#### Scenario: 文件变化后刷新
- **WHEN** 文件被 AI 或 Excel 修改
- **THEN** 预览换成新内容,当前工作表、选中的单元格、滚动位置和缩放不变
