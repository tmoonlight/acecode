// 权限确认弹窗的工具展示口径(纯函数,Node 单测)。
// 与 TUI 侧保持一致:工具名走 pascal_case_tool_name 同款转换
// (src/tui/tool_row_format.cpp),file_write/file_edit 只提示
// 「改哪个文件、多少行」,不再把参数 JSON(含完整文件内容)糊进弹窗。

import { SLIDE_THEMES } from './slides/themes.js';

// 对齐 C++ pascal_case_tool_name:下划线作分词符丢弃,词首小写字母转大写,
// 已是驼峰的名字(AskUserQuestion / EnterWorktree)原样保留。
export function pascalCaseToolName(name) {
  const s = String(name ?? '');
  let out = '';
  let upperNext = true;
  for (const ch of s) {
    if (ch === '_') {
      upperNext = true;
      continue;
    }
    out += upperNext && ch >= 'a' && ch <= 'z' ? ch.toUpperCase() : ch;
    upperNext = false;
  }
  return out;
}

// 行数统计:空串 0 行;结尾单个换行不额外计一行("a\n" 是 1 行)。
export function countLines(text) {
  const s = String(text ?? '');
  if (!s) return 0;
  const body = s.endsWith('\n') ? s.slice(0, -1) : s;
  return body === '' ? 1 : body.split('\n').length;
}

// apply_patch 补丁的 header 扫描(与 C++ apply_patch::summarize_patch_headers
// 同口径):只认 `*** Add/Delete/Update File:` 与紧随 Update 之后的
// `*** Move to:`,不校验信封与正文 —— 预览不该因为补丁格式错误而消失。
const PATCH_HEADERS = [
  ['*** Add File:', 'add'],
  ['*** Delete File:', 'delete'],
  ['*** Update File:', 'update'],
];

export function patchFileHeaders(text) {
  const headers = [];
  for (const raw of String(text ?? '').split(/\r\n|\r|\n/)) {
    const line = raw.trim();
    const match = PATCH_HEADERS.find(([prefix]) => line.startsWith(prefix));
    if (match) {
      const path = line.slice(match[0].length).trim();
      if (path) headers.push({ kind: match[1], path, movePath: '' });
      continue;
    }
    if (line.startsWith('*** Move to:') && headers.length > 0
      && headers[headers.length - 1].kind === 'update') {
      headers[headers.length - 1].movePath = line.slice('*** Move to:'.length).trim();
    }
  }
  return headers;
}

function patchTextFromArgs(a) {
  for (const key of ['input', 'patchText', 'patch']) {
    if (typeof a[key] === 'string' && a[key]) return a[key];
  }
  return '';
}

// 与后台的指令一一对应(slidesArchitecture.test.js 守着)。
export const SLIDE_ACTIONS = {
  set_text: '改文字', replace_text: '替换文字', format: '改样式', set_position: '移动', add_shape: '加形状',
  delete_shape: '删除对象', copy_shape: '复制对象', group: '组合', ungroup: '取消组合', add_picture: '加图片', crop_picture: '裁剪图片',
  add_table: '加表格', add_table_row: '加一行', delete_table_row: '删一行', add_table_column: '加一列', delete_table_column: '删一列',
  add_chart: '加图表', set_chart_data: '改图表数据', set_theme: '换主题', set_background: '改背景', set_layout: '换版式',
  set_notes: '写备注', add_slide: '新建页面', duplicate_slide: '复制页面', delete_slide: '删除页面', move_slide: '移动页面',
};
// 与后台的指令一一对应(documentActions.test.js 守着)。
export const DOCUMENT_ACTIONS = {
  docx_edit: {
    set_text: '改文字', replace_text: '替换文字', insert_paragraphs: '插入段落', delete_paragraphs: '删除段落', join_paragraph: '并入上一段',
    format: '改样式', set_style: '换段落样式', add_comment: '加批注', reply_comment: '回复', resolve_comment: '标为已解决', delete_comment: '删除',
  },
  xlsx_edit: {
    set_cells: '写入', clear: '清空', format: '改样式', add_comment: '加批注', reply_comment: '回复批注', resolve_comment: '标为已解决', delete_comment: '删除批注',
    set_note: '改批注',
  },
};
const MAX_EDIT_LINES = 8;

const oneLine = (content) => {
  const text = String(content ?? '').replace(/\s+/g, ' ').trim();
  return text.length > 60 ? `${text.slice(0, 60)}…` : text;
};
const withRest = (lines, count) => (count > MAX_EDIT_LINES ? [...lines, `另外 ${count - MAX_EDIT_LINES} 处`] : lines);

const themeName = (id) => SLIDE_THEMES.find((theme) => theme.id === id)?.name ?? id;

// 一条修改一行:第几页、做什么、新的文字。
function slideEditLines(edits) {
  return withRest(edits.slice(0, MAX_EDIT_LINES).map((edit) => {
    const action = SLIDE_ACTIONS[edit?.action] || String(edit?.action || '');
    const place = Number.isInteger(edit?.slide) ? `第 ${edit.slide} 页` : '全部页面';
    const content = edit?.action === 'replace_text' ? `${edit.find} → ${edit.replace}`
      : Array.isArray(edit?.texts) ? edit.texts.join(' / ')
        : Array.isArray(edit?.rows) ? edit.rows.flat().join(' / ')
          : edit?.text ?? edit?.image ?? edit?.title ?? themeName(edit?.theme) ?? edit?.layout ?? '';
    const text = oneLine(content);
    return `${place} ${action}${text ? `：${text}` : ''}`;
  }), edits.length);
}

function paragraphPlace(edit) {
  if (Number.isInteger(edit?.after)) return `第 ${edit.after} 段后`;
  if (Number.isInteger(edit?.before)) return `第 ${edit.before} 段前`;
  if (edit?.comment) return `批注 ${edit.comment}`;
  if (!Number.isInteger(edit?.paragraph)) return '全文';
  return Number.isInteger(edit.to) && edit.to !== edit.paragraph ? `第 ${edit.paragraph}–${edit.to} 段` : `第 ${edit.paragraph} 段`;
}

// 改样式时写明改了哪几样:单看「改样式」不知道要批准什么。
const FORMAT_NAMES = {
  bold: '加粗', italic: '斜体', underline: '下划线', strike: '删除线', wrap: '自动换行',
  size: '字号', color: '文字颜色', fill: '底色', font: '字体', align: '对齐', number_format: '数字格式',
};
function formatChanges(edit) {
  return Object.entries(FORMAT_NAMES).filter(([key]) => edit?.[key] !== undefined && edit[key] !== null)
    .map(([key, name]) => (edit[key] === true ? name : edit[key] === false ? `取消${name}` : `${name} ${edit[key]}`)).join('，');
}

// Word 写第几段,Excel 写工作表和地址;后面是新内容。
function documentEditLines(tool, edits) {
  const names = DOCUMENT_ACTIONS[tool];
  return withRest(edits.slice(0, MAX_EDIT_LINES).map((edit) => {
    const place = tool === 'docx_edit' ? paragraphPlace(edit)
      : [edit?.sheet, edit?.cell ?? edit?.range].filter(Boolean).join('!');
    const content = edit?.action === 'replace_text' ? `${edit.find} → ${edit.replace}`
      : edit?.action === 'format' ? formatChanges(edit)
        : edit?.values !== undefined ? [edit.values].flat(2).map((value) => value ?? '').join(' / ')
          : edit?.text ?? edit?.style ?? '';
    const text = oneLine(content);
    const name = edit?.action === 'resolve_comment' && edit.resolved === false ? '重新打开' : names[edit?.action] || String(edit?.action || '');
    return `${place} ${name}${text ? `：${text}` : ''}`.trim();
  }), edits.length);
}

const PATCH_KIND_MARK = { add: 'A', update: 'M', delete: 'D' };

// 返回 { toolLabel, kind, ... }:
//   kind='file'    → filePath + detail(文件写入/编辑的精简摘要)
//   kind='command' → command(bash,命令本身就是要审的内容)
//   kind='json'    → 无更好渲染的工具,调用方回退到紧凑 JSON 预览
export function buildPermissionToolPreview(tool, args) {
  const toolLabel = pascalCaseToolName(tool || 'tool') || 'Tool';
  const a = args && typeof args === 'object' && !Array.isArray(args) ? args : null;

  if (tool === 'apply_patch' && a) {
    const headers = patchFileHeaders(patchTextFromArgs(a));
    if (headers.length > 0) {
      // 单文件直接给路径;多文件给数量,detail 逐行列出 A/M/D + 路径
      // (Move 追加 -> 目标),不透出补丁正文。
      const filePath = headers.length === 1
        ? headers[0].path
        : `${headers.length} 个文件`;
      const detail = headers
        .map((h) => `${PATCH_KIND_MARK[h.kind]} ${h.path}${h.movePath ? ` -> ${h.movePath}` : ''}`)
        .join('\n');
      return { toolLabel, kind: 'file', filePath, detail };
    }
  }

  if (tool === 'file_write' && a && typeof a.file_path === 'string' && a.file_path) {
    return {
      toolLabel,
      kind: 'file',
      filePath: a.file_path,
      detail: `写入 ${countLines(a.content)} 行`,
    };
  }

  if (tool === 'file_edit' && a && typeof a.file_path === 'string' && a.file_path) {
    const oldLines = countLines(a.old_string);
    const newLines = countLines(a.new_string);
    let detail;
    if (oldLines === 0) {
      detail = `写入 ${newLines} 行`;
    } else if (newLines === 0) {
      detail = `删除 ${oldLines} 行`;
    } else {
      detail = `替换 ${oldLines} 行 → ${newLines} 行`;
    }
    if (a.replace_all === true) detail += '(所有匹配)';
    return { toolLabel, kind: 'file', filePath: a.file_path, detail };
  }

  if (tool === 'pptx_edit' && a && typeof a.file_path === 'string' && a.file_path && Array.isArray(a.edits)) {
    return { toolLabel, kind: 'file', filePath: a.file_path, detail: [...(a.create ? [`新建 PPT：${themeName(a.create)}`] : []), ...slideEditLines(a.edits)].join('\n') };
  }

  if (Object.hasOwn(DOCUMENT_ACTIONS, tool) && a && typeof a.file_path === 'string' && a.file_path && Array.isArray(a.edits)) {
    return { toolLabel, kind: 'file', filePath: a.file_path, detail: documentEditLines(tool, a.edits).join('\n') };
  }

  if (tool === 'bash' && a && typeof a.command === 'string') {
    return { toolLabel, kind: 'command', command: a.command };
  }

  return { toolLabel, kind: 'json' };
}
