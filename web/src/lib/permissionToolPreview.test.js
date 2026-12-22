import assert from 'node:assert/strict';
import {
  pascalCaseToolName,
  countLines,
  buildPermissionToolPreview,
  patchFileHeaders,
} from './permissionToolPreview.js';

function run(name, fn) {
  try {
    fn();
    console.log(`[pass] ${name}`);
  } catch (error) {
    console.error(`[fail] ${name}`);
    throw error;
  }
}

// 场景:权限弹窗头部显示工具名。
// 期望:与 TUI 的 pascal_case_tool_name 同口径 —— 下划线分词转 PascalCase,
// 已是驼峰的内置名原样保留,MCP 双下划线名同样逐词转换。
run('pascalCaseToolName 与 TUI 口径一致', () => {
  assert.equal(pascalCaseToolName('file_write'), 'FileWrite');
  assert.equal(pascalCaseToolName('bash'), 'Bash');
  assert.equal(pascalCaseToolName('AskUserQuestion'), 'AskUserQuestion');
  assert.equal(pascalCaseToolName('EnterWorktree'), 'EnterWorktree');
  assert.equal(pascalCaseToolName('mcp__server__snapshot'), 'McpServerSnapshot');
  assert.equal(pascalCaseToolName(''), '');
});

// 场景:统计 file_write content / file_edit old|new_string 的行数。
// 期望:空串 0 行;结尾单个换行不额外计行("a\n" 是 1 行不是 2 行)——
// 否则写入整文件(必带尾换行)时行数恒虚高 1。
run('countLines 行数统计边界', () => {
  assert.equal(countLines(''), 0);
  assert.equal(countLines(null), 0);
  assert.equal(countLines('a'), 1);
  assert.equal(countLines('a\n'), 1);
  assert.equal(countLines('a\nb'), 2);
  assert.equal(countLines('a\nb\n'), 2);
  assert.equal(countLines('\n'), 1);
});

// 场景:file_write 请求确认(弹窗此前直接糊整个参数 JSON,含完整文件内容)。
// 期望:kind='file',只给文件路径 + 「写入 N 行」,不透出 content 本体。
run('file_write 摘要为 路径 + 写入行数', () => {
  const view = buildPermissionToolPreview('file_write', {
    file_path: 'C:/proj/main.go',
    content: 'package main\nfunc main() {}\n',
  });
  assert.equal(view.toolLabel, 'FileWrite');
  assert.equal(view.kind, 'file');
  assert.equal(view.filePath, 'C:/proj/main.go');
  assert.equal(view.detail, '写入 2 行');
});

// 场景:file_edit 三种形态 —— 替换 / 新建(old 空)/ 删除(new 空),
// 以及 replace_all 全量替换。
// 期望:detail 分别为「替换 N 行 → M 行」「写入 M 行」「删除 N 行」,
// replace_all 追加「(所有匹配)」提示。
run('file_edit 摘要覆盖 替换/新建/删除/全量', () => {
  const replace = buildPermissionToolPreview('file_edit', {
    file_path: 'a.ts',
    old_string: 'x\ny\nz',
    new_string: 'x\nz',
  });
  assert.equal(replace.toolLabel, 'FileEdit');
  assert.equal(replace.kind, 'file');
  assert.equal(replace.detail, '替换 3 行 → 2 行');

  const create = buildPermissionToolPreview('file_edit', {
    file_path: 'a.ts',
    old_string: '',
    new_string: 'x\ny',
  });
  assert.equal(create.detail, '写入 2 行');

  const remove = buildPermissionToolPreview('file_edit', {
    file_path: 'a.ts',
    old_string: 'x\ny',
    new_string: '',
  });
  assert.equal(remove.detail, '删除 2 行');

  const all = buildPermissionToolPreview('file_edit', {
    file_path: 'a.ts',
    old_string: 'x',
    new_string: 'y',
    replace_all: true,
  });
  assert.equal(all.detail, '替换 1 行 → 1 行(所有匹配)');
});

// 场景:apply_patch(GPT / Codex 系模型的编辑工具)请求确认,一份补丁改多个文件。
// 期望:kind='file';单文件时 filePath 是该文件,多文件时是「N 个文件」;detail
// 逐行 A/M/D + 路径,Move 追加 -> 目标;不透出补丁正文。header 扫描不校验信封,
// 缺信封的补丁也能出预览;patchText 别名同样识别;没有任何 header → 回退 json。
run('apply_patch 列出补丁涉及的文件与操作', () => {
  const patch = [
    '*** Begin Patch',
    '*** Add File: new.txt',
    '+hello',
    '*** Update File: src/a.py',
    '*** Move to: src/b.py',
    '@@',
    '-x',
    '+y',
    '*** Delete File: old.txt',
    '*** End Patch',
  ].join('\n');
  assert.deepEqual(patchFileHeaders(patch), [
    { kind: 'add', path: 'new.txt', movePath: '' },
    { kind: 'update', path: 'src/a.py', movePath: 'src/b.py' },
    { kind: 'delete', path: 'old.txt', movePath: '' },
  ]);

  const multi = buildPermissionToolPreview('apply_patch', { input: patch });
  assert.equal(multi.toolLabel, 'ApplyPatch');
  assert.equal(multi.kind, 'file');
  assert.equal(multi.filePath, '3 个文件');
  assert.equal(multi.detail, 'A new.txt\nM src/a.py -> src/b.py\nD old.txt');
  assert.equal(multi.detail.includes('hello'), false);

  const single = buildPermissionToolPreview('apply_patch', {
    patchText: '*** Update File: only.txt\n-1\n+2\n',
  });
  assert.equal(single.kind, 'file');
  assert.equal(single.filePath, 'only.txt');
  assert.equal(single.detail, 'M only.txt');

  assert.equal(buildPermissionToolPreview('apply_patch', { input: 'garbage' }).kind, 'json');
});

// 场景:pptx_edit 请求确认,参数是一串修改指令。
// 期望:一条一行说清第几页、做什么、新的文字;太长的折成「另外 N 处」;不把整段 JSON 丢给用户看。
run('pptx_edit 逐条说明要改什么', () => {
  const view = buildPermissionToolPreview('pptx_edit', {
    file_path: 'C:/work/deck.pptx',
    edits: [
      { action: 'set_text', slide: 2, shape: 3, text: '第一行\n第二行' },
      { action: 'replace_text', find: '2026', replace: '2027' },
      { action: 'delete_slide', slide: 4 },
    ],
  });
  assert.equal(view.kind, 'file');
  assert.equal(view.filePath, 'C:/work/deck.pptx');
  assert.equal(view.detail, '第 2 页 改文字：第一行 第二行\n全部页面 替换文字：2026 → 2027\n第 4 页 删除页面');
  const made = buildPermissionToolPreview('pptx_edit', { file_path: 'a.pptx', create: 'business', edits: [
    { action: 'add_slide', slide: 1, layout: '标题和内容', texts: ['要点', '第一条'] },
    { action: 'add_table', slide: 2, rows: [['地区', '收入'], ['华东', '12']] },
    { action: 'set_theme', theme: 'dark' }] });
  assert.equal(made.detail, '新建 PPT：商务\n第 1 页 新建页面：要点 / 第一条\n第 2 页 加表格：地区 / 收入 / 华东 / 12\n全部页面 换主题：深色');
  const many = buildPermissionToolPreview('pptx_edit', { file_path: 'a.pptx', edits: Array(10).fill({ action: 'delete_slide', slide: 1 }) });
  assert.equal(many.detail.split('\n').at(-1), '另外 2 处');
  assert.equal(buildPermissionToolPreview('pptx_edit', { file_path: 'a.pptx' }).kind, 'json');
});

// 场景:改 Word / Excel 请求确认。
// 期望:每条写明第几段或哪个单元格、做什么、新内容;改样式写明改了哪几样,不只写「改样式」。
run('docx_edit 与 xlsx_edit 逐条写明位置和新内容', () => {
  const word = buildPermissionToolPreview('docx_edit', { file_path: 'a.docx', revision: 'x', edits: [
    { action: 'set_text', paragraph: 3, text: '新的\n两段' },
    { action: 'replace_text', find: '甲', replace: '乙' },
    { action: 'insert_paragraphs', after: 5, text: '补充' },
    { action: 'delete_paragraphs', paragraph: 7, to: 9 },
    { action: 'format', paragraph: 2, bold: true, italic: false, size: 14 },
    { action: 'set_style', paragraph: 1, style: 'heading 1' }] });
  assert.equal(word.kind, 'file');
  assert.equal(word.detail, ['第 3 段 改文字：新的 两段', '全文 替换文字：甲 → 乙', '第 5 段后 插入段落：补充', '第 7–9 段 删除段落',
    '第 2 段 改样式：加粗，取消斜体，字号 14', '第 1 段 换段落样式：heading 1'].join('\n'));
  // 批注:以前确认框里写的是 add_comment 这样的英文代号,回复、解决还被写成改「全文」。
  assert.equal(buildPermissionToolPreview('docx_edit', { file_path: 'a.docx', edits: [
    { action: 'join_paragraph', paragraph: 4 },
    { action: 'add_comment', paragraph: 3, match: '甲', text: '请核对' },
    { action: 'reply_comment', comment: '2', text: '已改' },
    { action: 'resolve_comment', comment: '2' },
    { action: 'resolve_comment', comment: '5', resolved: false },
    { action: 'delete_comment', comment: '7' }] }).detail,
  ['第 4 段 并入上一段', '第 3 段 加批注：请核对', '批注 2 回复：已改', '批注 2 标为已解决', '批注 5 重新打开', '批注 7 删除'].join('\n'));
  assert.equal(buildPermissionToolPreview('xlsx_edit', { file_path: 'a.xlsx', edits: [
    { action: 'reply_comment', sheet: '销售', cell: 'B4', text: '已核对' }, { action: 'set_note', sheet: '销售', cell: 'C1', text: '旧' }] }).detail,
  '销售!B4 回复批注：已核对\n销售!C1 改批注：旧');
  const sheet = buildPermissionToolPreview('xlsx_edit', { file_path: 'a.xlsx', revision: 'x', edits: [
    { action: 'set_cells', sheet: '销售', cell: 'B2', values: [['华东', 12], [null, '=SUM(B2:B3)']] },
    { action: 'set_cells', cell: 'B2', values: 5 },
    { action: 'clear', sheet: '销售', range: 'C1:C9' },
    { action: 'format', sheet: '销售', range: 'D:D', number_format: '0.0%', fill: 'none' }] });
  assert.equal(sheet.detail, ['销售!B2 写入：华东 / 12 / / =SUM(B2:B3)', 'B2 写入：5', '销售!C1:C9 清空', '销售!D:D 改样式：底色 none，数字格式 0.0%'].join('\n'));
  assert.equal(buildPermissionToolPreview('xlsx_edit', { file_path: 'a.xlsx' }).kind, 'json');
});

// 场景:bash 请求确认 —— 命令本身就是用户要审的内容。
// 期望:kind='command',原样透出 command(截断由渲染层负责)。
run('bash 透出命令本体', () => {
  const view = buildPermissionToolPreview('bash', { command: 'rm -rf build' });
  assert.equal(view.toolLabel, 'Bash');
  assert.equal(view.kind, 'command');
  assert.equal(view.command, 'rm -rf build');
});

// 场景:其他工具(MCP / memory_write 等)以及参数缺失/异形的降级路径 ——
// file_path 缺失、args 是字符串(后端 JSON parse 失败原样透传)、args 是数组。
// 期望:一律 kind='json' 回退到紧凑 JSON 预览,不抛异常。
run('未识别工具与异形参数回退 json', () => {
  assert.equal(buildPermissionToolPreview('memory_write', { path: 'x' }).kind, 'json');
  assert.equal(buildPermissionToolPreview('file_write', {}).kind, 'json');
  assert.equal(buildPermissionToolPreview('file_edit', { old_string: 'x' }).kind, 'json');
  assert.equal(buildPermissionToolPreview('bash', 'not-json').kind, 'json');
  assert.equal(buildPermissionToolPreview('file_write', ['a']).kind, 'json');
  const fallback = buildPermissionToolPreview(undefined, undefined);
  assert.equal(fallback.kind, 'json');
  assert.equal(fallback.toolLabel, 'Tool');
});
