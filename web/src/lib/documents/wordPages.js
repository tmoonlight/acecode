import { HEAD_ROW, KEEP_LINES, KEEP_NEXT } from './wordFlow.js';

// Word 预览的分页。预览库只认得一种写法:正文段落里直接放着的第一个分页符。其余的(段前分页、一段里的第二个分页符、
// 修订和链接里的分页符)都会漏掉,后面的内容接着上一页画;「连续」的分节反而会被拆成两页。
// 这里在画之前把文档整理成它认得的样子:凡是要换页的地方,都是上一段末尾的一个分页符。
const SPLIT_INSIDE = new Set(['run', 'hyperlink', 'smartTag', 'inserted']);
const MARKS = new Set(['bookmarkStart', 'bookmarkEnd', 'commentRangeStart', 'commentRangeEnd']);
const MAX_STYLE_DEPTH = 20;

const pageBreakRun = () => ({ type: 'run', children: [{ type: 'break', break: 'page' }] });
const visible = (node) => !MARKS.has(node.type) && !node.fieldRun && (node.type === 'text' ? !!node.text
  : SPLIT_INSIDE.has(node.type) ? node.children.some(visible) : true);

// 按分页符切开。Word 上次排版留下的自动换页记号去掉:改过文件以后它就不准了。
function splitAtPageBreaks(children) {
  const pieces = [[]];
  for (const child of children) {
    if (child.type === 'break' && child.break === 'lastRenderedPageBreak') continue;
    if (child.type === 'break' && child.break === 'page') pieces.push([]);
    else if (SPLIT_INSIDE.has(child.type)) {
      const parts = splitAtPageBreaks(child.children);
      parts.forEach((part, index) => {
        if (index) pieces.push([]);
        if (part.length || parts.length === 1) pieces.at(-1).push({ ...child, children: part });
      });
    } else pieces.at(-1).push(child);
  }
  return pieces;
}

// 样式里开着某一项(段前分页、与下段同页……)的有哪些,自己没写的看上级样式。
function stylesWith(styles, name) {
  const byId = new Map(styles.filter(({ id }) => id != null).map((style) => [style.id, style]));
  const resolve = (style) => {
    for (let depth = 0; style && depth < MAX_STYLE_DEPTH; depth += 1) {
      const own = style.paragraphProps?.[name];
      if (own != null) return own;
      style = byId.get(style.basedOn);
    }
    return false;
  };
  return new Set([...byId.values()].filter(resolve).map(({ id }) => id));
}

const addClass = (block, name) => { block.className = `${block.className ?? ''} ${name}`.trim(); };

// 自动断页(wordFlow.js)要知道的几样,写成类名带到页面上。
function markKeeping(blocks, styles) {
  const keep = [['keepNext', KEEP_NEXT], ['keepLines', KEEP_LINES]].map(([name, className]) => [name, className, stylesWith(styles, name)]);
  const visit = (block) => {
    if (block.type === 'paragraph') {
      for (const [name, className, on] of keep) if (block[name] ?? on.has(block.styleName)) addClass(block, className);
    } else if (block.type === 'row' && 'isHeader' in block && block.isHeader !== false) addClass(block, HEAD_ROW);
    if (block.type === 'table' || block.type === 'row' || block.type === 'cell') block.children.forEach(visit);
  };
  blocks.forEach(visit);
}

// 没写样式的段落就是「正文」样式。库不这么认:正文样式里改过的字体、字号会被文档的默认值盖住,所以给它们写上。
export function nameDefaultStyle({ documentPart, stylesPart, footnotesPart, endnotesPart, parts }) {
  const id = stylesPart?.styles.find(({ isDefault, target }) => isDefault && target === 'p')?.id;
  if (!id) return;
  const visit = (node) => {
    if (node.type === 'paragraph') node.styleName ??= id;
    node.children?.forEach(visit);
  };
  visit(documentPart.body);
  for (const { rootElement } of parts) if (rootElement) visit(rootElement);
  for (const part of [footnotesPart, endnotesPart]) part?.notes?.forEach(visit);
}

// 没写纸张大小、页边距的节(脚本生成的文件里有):照 Word 打开时的默认值补上,不然画出来没有纸边,也断不了页。
const DEFAULT_SIZE = { width: '595.3pt', height: '841.9pt' };
const DEFAULT_MARGINS = { left: '90pt', right: '90pt', top: '72pt', bottom: '72pt', header: '42.55pt', footer: '49.6pt', gutter: '0pt' };
export function completeSections({ documentPart: { body } }) {
  body.props ??= {};
  for (const section of [...body.children.map(({ sectionProps }) => sectionProps).filter(Boolean), body.props]) {
    if (!section.pageSize?.width || !section.pageSize.height) section.pageSize = { ...DEFAULT_SIZE };
    section.pageMargins ??= { ...DEFAULT_MARGINS };
  }
}

// 返回正文的每一块和它在第几节(placed),以及每一页开头在第几节(pageSections)。
export function arrangePages({ documentPart: { body }, stylesPart }) {
  const styles = stylesPart?.styles ?? [];
  const starting = stylesWith(styles, 'pageBreakBefore');
  markKeeping(body.children, styles);
  // 换页由这里统一安排,不让库再按样式拆一次。
  for (const { paragraphProps } of styles) if (paragraphProps) paragraphProps.pageBreakBefore = false;
  // 一节从哪里开始,写在它自己末尾的分节设置里。
  const sections = [...body.children.map(({ sectionProps }) => sectionProps).filter(Boolean), body.props];
  let section = 0;
  let fresh = true; // 正在一页的开头
  const blocks = [];
  const breakPage = () => {
    if (blocks.at(-1)?.type === 'paragraph') blocks.at(-1).children.push(pageBreakRun());
    else blocks.push({ type: 'paragraph', cssStyle: { display: 'none' }, children: [pageBreakRun()] });
    fresh = true;
  };
  const placed = [];
  const pageSections = [];
  const add = (block) => {
    blocks.push(block);
    placed.push({ block, section });
    if (fresh) pageSections.push(section);
    fresh = false;
  };

  for (const block of body.children) {
    // 表格第一格里的段前分页,整张表换到下一页。
    const first = block.type === 'table' ? block.children[0]?.children[0]?.children[0] : block;
    if (first?.type === 'paragraph' && (first.pageBreakBefore ?? starting.has(first.styleName)) && !fresh) breakPage();
    if (block.type !== 'paragraph') {
      add(block);
      continue;
    }
    const pieces = splitAtPageBreaks(block.children);
    const main = Math.max(0, pieces.findIndex((piece) => piece.some(visible)));
    // 段落编号的书签和列表序号跟着有字的那一截走。
    if (main) pieces[main].unshift(...pieces[0].filter(({ type }) => MARKS.has(type)));
    const ends = pieces.length > 1 && !pieces.at(-1).some(visible); // 分页符就在段尾:下一页从下一段开始
    const count = pieces.length - (ends ? 1 : 0);
    for (let index = 0; index < count; index += 1) {
      add({
        ...block,
        children: main && !index ? pieces[0].filter(({ type }) => !MARKS.has(type)) : pieces[index],
        sectionProps: index === count - 1 ? block.sectionProps : undefined,
        ...(index !== main && { numbering: { id: 'none', level: 0 } }),
      });
      if (index < count - 1 || ends) breakPage();
    }
    if (block.sectionProps) {
      section += 1;
      if (sections[section]?.type !== 'continuous' && !fresh) breakPage();
    }
  }
  body.children = blocks;
  return { placed, pageSections };
}
