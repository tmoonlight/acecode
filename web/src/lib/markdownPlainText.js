// 助手写的 Markdown 放到只能显示纯文字的地方(系统通知、宫格小窗、桌宠卡片、
// 提问框)之前,先在这里去掉格式符号。
//
// 三个函数对应三种输入,不要混用:
//   - markdownToPlainText:完整回复。按对话里的同一套规则解析,取读者看到的文字。
//   - stripInlineMarks:提问、按钮这类短文案。只去掉加粗、删除线、反引号和链接语法,
//     其余原样保留(路径里的反斜杠、`__init__.py`、`2*3*4`、编号、换行)。
//   - stripMarkdownMarks:流式输出的末尾片段。标记常常只剩一半,解析器认不出来,
//     只能按字符清理。
//
// 必须先转换再截断:先截断会把 `**` 切成一半,剩下的半个标记去不掉。

import MarkdownIt from 'markdown-it';
import markdownItCjkFriendly from 'markdown-it-cjk-friendly';

// 通知最多显示 80 字,超长回复没有必要整篇解析。
const DEFAULT_MAX_SOURCE = 20_000;
const FIGURE_FENCES = new Set(['visual', 'mermaid']);

const blockParser = new MarkdownIt({ html: false, linkify: false }).use(markdownItCjkFriendly);

const inlineParser = new MarkdownIt({ html: false, linkify: false })
  .use(markdownItCjkFriendly)
  .disable(['escape', 'entity', 'autolink']);

function inlineText(tokens) {
  let out = '';
  for (const token of tokens || []) {
    if (token.type === 'text' || token.type === 'code_inline' || token.type === 'image') out += token.content;
    else if (token.type === 'softbreak' || token.type === 'hardbreak') out += ' ';
  }
  return out.trim();
}

function fenceText(token) {
  const lang = String(token.info || '').trim().split(/\s+/)[0].toLowerCase();
  return FIGURE_FENCES.has(lang) ? '可视化图表' : token.content.trim();
}

// 每个段落 / 标题 / 列表项一行。代码块和表格默认跳过;整条回复只有代码或表格时
// 退回显示其中的文字,不返回空串。
export function markdownToPlainText(src, { maxSource = DEFAULT_MAX_SOURCE } = {}) {
  const source = String(src ?? '').slice(0, maxSource);
  if (!source.trim()) return '';
  let tokens;
  try {
    tokens = blockParser.parse(source, {});
  } catch {
    return stripMarkdownMarks(source).trim();
  }
  const prose = [];
  const fallback = [];
  let tableDepth = 0;
  let itemStart = false;
  for (const token of tokens) {
    if (token.type === 'table_open') tableDepth += 1;
    else if (token.type === 'table_close') tableDepth -= 1;
    else if (token.type === 'list_item_open') itemStart = true;
    else if (token.type === 'fence' || token.type === 'code_block') fallback.push(fenceText(token));
    else if (token.type === 'inline') {
      let text = inlineText(token.children);
      if (itemStart) text = text.replace(/^\[[ xX]\]\s+/, ''); // 任务清单的方框
      itemStart = false;
      if (text) (tableDepth > 0 ? fallback : prose).push(text);
    }
  }
  return (prose.length > 0 ? prose : fallback).filter(Boolean).join('\n');
}

function stripInlineLine(line) {
  const indent = line.match(/^\s*/)[0];
  const body = line.slice(indent.length);
  if (!/[*~`[]/.test(body)) return line;
  const children = inlineParser.parseInline(body, {})[0]?.children || [];
  const links = [];
  let out = indent;
  for (const token of children) {
    if (token.type === 'link_open') {
      links.push({ href: token.attrGet('href') || '', from: out.length });
    } else if (token.type === 'link_close') {
      const link = links.pop();
      if (link?.href && out.slice(link.from) !== link.href) out += ` (${link.href})`;
    } else if (token.type === 'text' || token.type === 'code_inline' || token.type === 'image') {
      out += token.content;
    } else if (token.markup !== '**' && token.markup !== '~~') {
      out += token.markup; // 单个 * 和下划线可能是算式或文件名的一部分
    }
  }
  return out;
}

export function stripInlineMarks(src) {
  const source = String(src ?? '');
  try {
    return source.split('\n').map(stripInlineLine).join('\n');
  } catch {
    return source;
  }
}

const isAsciiWord = (ch) => /[A-Za-z0-9]/.test(ch);
const isBlank = (ch) => ch === '' || /\s/.test(ch);

export function stripMarkdownMarks(src) {
  return String(src ?? '')
    .replace(/```[\w-]*/g, ' ')
    .replace(/^\s*(?:>\s?)+/gm, '')
    .replace(/^\s{0,3}#{1,6}\s+/gm, '')
    .replace(/^\s*[*+-]\s+/gm, '')
    .replace(/\[([^\]]*)\]\([^)]*\)/g, '$1')
    .replace(/`+|\*{2,}|~~/g, '')
    // 单个星号:两侧都是字母数字(2*3)或都是空白(2 * 3)时是内容,其余当斜体标记。
    .replace(/\*/g, (mark, offset, text) => {
      const before = text.charAt(offset - 1);
      const after = text.charAt(offset + 1);
      const literal = (isAsciiWord(before) && isAsciiWord(after))
        || (before !== '' && isBlank(before) && isBlank(after));
      return literal ? mark : '';
    });
}
