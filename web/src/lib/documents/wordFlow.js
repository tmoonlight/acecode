// Word 预览里自然排满的内容按页断开。
//
// 预览库只在分页符处换页,两个分页符之间的内容画成一张长页。这里量出每一块、每一行画在哪里,在该换页的地方撑开一段空白,
// 再在后面垫上一张张白纸。段落和表格仍是原来那一个元素,没有被切成两半:选中、批注、就地改字都不受影响。
//
// - 先全部读完再写,只引起一次重排。内容变了就从头再来一遍;放大缩小是整体变换(useWordZoom.js),断页的位置不变。
// - 规则照 Word:一段至少留两行在一页上;「与下段同页」「段中不分页」;标题行在下一页重复;一行单元格太高时从中间断开。
// - 比一页还高又断不开的(大图、分栏),那一页跟着变高。
import { PARAGRAPH_ATTRIBUTE } from './wordParagraphs.js';
import { setLines } from './wordLines.js';
import { fillWord, holdBack, takeBack } from './wordFill.js';
import { canPatch, patchWord, watchWord, withoutWatching } from './wordPatch.js';
import { placeRunning, restoreRunning } from './wordRunning.js';

export const KEEP_NEXT = 'ace-word-keep-next';
export const KEEP_LINES = 'ace-word-keep-lines';
export const HEAD_ROW = 'ace-word-head-row';
const PAGE = 'section.ace-docx-preview-doc';
const GAP = 'ace-word-gap';
const SHEET = 'ace-word-sheet';
const ADDED = 'data-word-added'; // 这里加进去的元素,重排时整个去掉
const PX_PER_PT = 96 / 72;
const SPACE_BETWEEN = 30; // 两张纸之间,与预览库写的外边距相同
const TOLERANCE = 1.5;
const LINE_COVER = 2; // 盖住竖线的窄条,竖线两边各这么宽
const GAP_COLOR = 'gray'; // 两张纸之间,与预览库写的相同
const MIN_ROOM = 40;
const TALL_ROW = 0.25; // 单元格一行高过这么多(一页的几成)就从中间断开
const MAX_PAGES = 2000;
const UNBREAKABLE = 'div,svg,table,iframe,canvas,math';

const px = (value) => (parseFloat(value) || 0) * (/pt$/.test(value) ? PX_PER_PT : 1);

// 段里每一行的上下边(相对 origin)。
function linesOf(paragraph, origin) {
  const range = document.createRange();
  range.selectNodeContents(paragraph);
  const lines = [];
  for (const { top, bottom, height } of range.getClientRects()) {
    if (!height) continue;
    const last = lines.at(-1);
    if (last && (top + bottom) / 2 - origin < last.bottom) {
      last.top = Math.min(last.top, top - origin);
      last.bottom = Math.max(last.bottom, bottom - origin);
    } else lines.push({ top: top - origin, bottom: bottom - origin });
  }
  return lines;
}

// 中线在 y 以下的第一个字(或图片)。
function firstBelow(paragraph, y) {
  const walker = document.createTreeWalker(paragraph, NodeFilter.SHOW_TEXT | NodeFilter.SHOW_ELEMENT);
  const range = document.createRange();
  const below = (rect) => rect && rect.height > 0 && (rect.top + rect.bottom) / 2 > y;
  for (let node = walker.nextNode(); node; node = walker.nextNode()) {
    if (node.nodeType === 1) {
      if (node.localName === 'img' && below(node.getBoundingClientRect())) return { node, offset: 0 };
      continue;
    }
    range.selectNodeContents(node);
    if (!below([...range.getClientRects()].at(-1))) continue;
    let low = 0;
    let high = node.length - 1;
    while (low < high) {
      const middle = (low + high) >> 1;
      range.setStart(node, middle);
      range.setEnd(node, middle + 1);
      if (below([...range.getClientRects()].at(-1))) high = middle;
      else low = middle + 1;
    }
    if (low && /[\udc00-\udfff]/.test(node.data[low])) low -= 1;
    return { node, offset: low };
  }
  return null;
}

// 一页一页往下排。shift 是到目前为止一共撑开了多少;limit 是这一页内容的下边界。
class Flow {
  constructor({ top, height, room, between }) {
    Object.assign(this, { top, height, room, between, shift: 0, sheets: [{ top: 0, height }], limit: top + room, writes: [], strips: [], empty: true });
  }

  fits(bottom) {
    return bottom + this.shift <= this.limit + TOLERANCE;
  }

  // 从原来在 y 的内容起换到下一页,返回要撑开多少。extra 是下一页开头另外要占的高度(重复的标题行)。
  turn(y, extra = 0) {
    const last = this.sheets.at(-1);
    const start = last.top + last.height + this.between;
    if (this.sheets.length >= MAX_PAGES) return 0;
    this.sheets.push({ top: start, height: this.height });
    const gap = start + this.top + extra - y - this.shift;
    this.shift += gap;
    this.limit = start + this.top + this.room;
    this.empty = true;
    return gap;
  }

  // 断不开又放不下:这一页变高。
  grow(bottom) {
    const more = bottom + this.shift - this.limit;
    if (more <= TOLERANCE) return;
    this.sheets.at(-1).height += more;
    this.limit += more;
  }

  run(items) {
    let first = 0; // 这一页上的第一块;opened 表示它就在一页的开头,前面没有别的内容
    let opened = this.empty;
    for (let index = 0; index < items.length; index += 1) {
      const { element, rect } = items[index];
      if (!rect.height) continue;
      if (this.empty) [first, opened] = [index, true];
      if (this.fits(rect.bottom)) {
        this.empty = false;
        continue;
      }
      if (this.breakInside(element, rect)) {
        [first, opened] = [index + 1, false];
        this.empty = false;
        continue;
      }
      if (this.empty) { // 已经在一页的开头,换页也没用
        this.grow(rect.bottom);
        this.empty = false;
        continue;
      }
      // 前面「与下段同页」的跟着一起走;一整页都是的话就不管它了。
      let from = index;
      while (from > first && items[from - 1].element.classList.contains(KEEP_NEXT)) from -= 1;
      if (from === first && opened) from = index;
      const { element: moved, rect: { top } } = items[from];
      const previous = items.slice(0, from).findLast((item) => item.rect.height);
      const before = (previous ? previous.rect.bottom : top - px(getComputedStyle(moved).marginTop)) + this.shift;
      this.turn(top);
      this.writes.push({ kind: 'block', element: moved, space: top + this.shift - before });
      index = from - 1;
    }
  }

  breakInside(element, rect) {
    if (element.localName === 'table') return this.breakTable(element);
    if (element.localName !== 'p' || element.classList.contains(KEEP_LINES) || element.querySelector(UNBREAKABLE)) return false;
    const lines = linesOf(element, this.origin);
    const edge = (index) => (index < lines.length - 1 ? (lines[index].bottom + lines[index + 1].top) / 2 : rect.bottom);
    let broken = false;
    for (let from = 0; ;) {
      if (this.fits(rect.bottom)) return broken;
      let count = 0;
      while (from + count < lines.length && this.fits(edge(from + count))) count += 1;
      // 一段分在两页,两边都至少两行。
      if (lines.length - from - count < 2) count = lines.length - from - 2;
      if (count < 2 && !(broken && count > 0)) {
        if (!broken) return false;
        this.grow(rect.bottom);
        return true;
      }
      const y = edge(from + count - 1);
      const at = firstBelow(element, this.origin + y);
      if (!at) return broken;
      this.writes.push({ kind: 'line', at, space: this.turn(y) });
      broken = true;
      from += count;
    }
  }

  breakTable(table) {
    const rows = [...table.rows].map((element) => ({ element, rect: this.rectOf(element) }));
    const heads = [];
    for (const { element, rect } of rows) {
      if (!element.classList.contains(HEAD_ROW)) break;
      heads.push({ element, height: rect.height });
    }
    if (heads.length === rows.length || heads.some(({ element }) => [...element.cells].some((cell) => cell.rowSpan > heads.length)) || heads.reduce((sum, { height }) => sum + height, 0) > this.room / 2) heads.length = 0;
    const headHeight = heads.reduce((sum, { height }) => sum + height, 0);
    const start = this.empty;
    let broken = false;
    for (let index = 0; index < rows.length; index += 1) {
      const { element, rect } = rows[index];
      if (!rect.height || this.fits(rect.bottom)) continue;
      // 高的一行从中间断开,不高的整行换页。
      if (rect.height > this.room * TALL_ROW && this.breakRow(element, rect)) {
        broken = true;
        continue;
      }
      if (index <= heads.length && !broken) { // 前面一行都没有,或者只有标题行:整张换页
        if (!start) return false;
        this.grow(rect.bottom);
        continue;
      }
      // 上面合并下来的单元格跨过这里:它还占着自己那几列,标题行就不重复了。
      const spanning = rows.slice(0, index).flatMap((above, step) => [...above.element.cells].filter((cell) => cell.style.display !== 'none' && step + cell.rowSpan > index));
      const repeated = spanning.length ? 0 : headHeight;
      const { bottom } = rows[index - 1].rect;
      const from = bottom + this.shift;
      const space = this.turn(rect.top, repeated);
      this.writes.push({ kind: 'row', element, space: space - repeated, heads: repeated ? heads.map((head) => head.element) : [], spanning });
      if (spanning.length) this.cover(this.sheets.length - 2, spanning, from);
      broken = true;
      if (!this.fits(rect.bottom) && !this.breakRow(element, rect)) this.grow(rect.bottom);
    }
    return broken || start;
  }

  // 一行里各格各自往下排,最后这一行有多高由最靠下的一格定。
  breakRow(row, rect) {
    const cells = [...row.cells].filter((cell) => cell.style.display !== 'none' && cell.rowSpan === 1).map((cell) => {
      const flow = Object.assign(Object.create(Flow.prototype), this, { sheets: this.sheets.map((sheet) => ({ ...sheet })), writes: [], strips: [], empty: false });
      const items = this.itemsOf(cell);
      flow.run(items);
      const bottom = items.findLast((item) => item.rect.height)?.rect.bottom ?? rect.top;
      const moved = flow.writes[0]?.kind === 'block' && flow.writes[0].element === items.find((item) => item.rect.height)?.element;
      return { cell, flow, bottom, end: bottom + flow.shift, moved };
    });
    const from = this.sheets.length - 1;
    // 哪一格都没能在这一页留下内容:不如整行换页。
    if (!cells.some(({ flow }) => flow.sheets.length > this.sheets.length) || cells.every(({ moved, bottom }) => moved || bottom === rect.top)) return false;
    const lowest = cells.reduce((best, item) => (item.end > best.end ? item : best));
    this.shift = lowest.end - Math.max(...cells.map(({ bottom }) => bottom));
    Object.assign(this, { sheets: lowest.flow.sheets, limit: lowest.flow.limit });
    for (const { flow } of cells) {
      this.writes.push(...flow.writes);
      this.strips.push(...flow.strips);
    }
    for (let index = from; index < this.sheets.length - 1; index += 1) this.cover(index, cells.map(({ cell }) => cell));
    return true;
  }

  // 单元格跨过第 index 张和下一张之间:盖住中间的竖线(有底色的整格盖住),两头补上横线。
  cover(index, cells, from = this.sheets[index].top + this.sheets[index].height - (this.height - this.top - this.room)) {
    const next = this.sheets[index + 1].top;
    const paper = this.sheets[index].top + this.sheets[index].height;
    for (const cell of cells) {
      const { left, width } = this.rectOf(cell);
      const { borderLeftWidth, borderLeftStyle, borderLeftColor, backgroundColor } = getComputedStyle(cell);
      const line = borderLeftStyle === 'none' ? '' : `${borderLeftWidth} ${borderLeftStyle} ${borderLeftColor}`;
      const shaded = !/^(transparent|rgba\(.*, 0\))$/.test(backgroundColor);
      this.strips.push({ top: from, bottom: next + this.top, paper, next, left, width, line, shaded });
    }
  }

  rectOf(element) {
    const { top, bottom, height, left, width } = element.getBoundingClientRect();
    return { top: top - this.origin, bottom: bottom - this.origin, height, left: left - this.left, width };
  }

  itemsOf(container) {
    return [...container.children].filter((element) => element.localName !== 'style').map((element) => ({ element, rect: this.rectOf(element) }));
  }
}

function clear(host) {
  for (const element of host.querySelectorAll(`[${ADDED}]`)) {
    const { parentNode } = element;
    element.remove();
    if (element.classList.contains(GAP)) parentNode.normalize();
  }
  for (const element of host.querySelectorAll('[data-word-space]')) {
    element.style.marginTop = element.dataset.wordSpace;
    element.removeAttribute('data-word-space');
  }
  for (const cell of host.querySelectorAll('[data-word-span]')) {
    cell.rowSpan = Number(cell.dataset.wordSpan);
    cell.removeAttribute('data-word-span');
  }
  for (const page of host.querySelectorAll(`${PAGE}[data-word-flow]`)) {
    page.style.minHeight = page.dataset.wordFlow;
    page.removeAttribute('data-word-flow');
  }
  for (const page of host.querySelectorAll(PAGE)) {
    page.style.maxHeight = '';
    restoreRunning(page);
  }
}

function measure(page) {
  const box = page.getBoundingClientRect();
  const articles = [...page.querySelectorAll(':scope > article')];
  if (!articles.length || !page.style.minHeight) return null;
  const height = px(page.style.minHeight);
  if (box.height <= height + TOLERANCE) return null;
  const footer = page.querySelector(':scope > footer');
  const contents = [...page.children].filter((element) => element.localName !== 'header' && element !== footer && !element.hasAttribute(ADDED));
  const top = articles[0].getBoundingClientRect().top - box.top;
  const below = box.bottom - contents.at(-1).getBoundingClientRect().bottom;
  const room = height - top - below;
  if (room < MIN_ROOM) return null;
  const flow = new Flow({ top, height, room, between: SPACE_BETWEEN });
  Object.assign(flow, { origin: box.top, left: box.left });
  for (const element of contents) {
    const single = element.localName !== 'article' || Number(getComputedStyle(element).columnCount) > 1;
    flow.run(single ? [{ element, rect: flow.rectOf(element) }] : flow.itemsOf(element));
  }
  return flow.sheets.length > 1 || flow.sheets[0].height > height + TOLERANCE ? { page, flow } : null;
}

const markAdded = (element) => {
  element.setAttribute(ADDED, '');
  element.setAttribute('contenteditable', 'false');
};
const added = (name, className, style = {}) => {
  const element = document.createElement(name);
  element.className = className;
  markAdded(element);
  Object.assign(element.style, style);
  return element;
};

const size = (value) => `${value}px`;

function write({ page, flow }) {
  const { backgroundColor } = page.style; // 文档自己的底色画在纸上,不画在两张纸之间
  // 从后往前:同一段文字里靠前的位置不受影响。
  for (const { kind, element, at, space, heads, spanning } of flow.writes.reverse()) {
    if (kind === 'block') {
      element.dataset.wordSpace = element.style.marginTop;
      element.style.marginTop = size(space);
    } else if (kind === 'line') {
      const gap = added('i', GAP, { height: size(space) });
      const next = at.node.nodeType === 3 && at.offset ? at.node.splitText(at.offset) : at.node;
      next.before(gap);
    } else {
      const table = element.closest('table');
      const row = added('tr', '');
      const cell = row.insertCell();
      const columns = Math.max(1, ...[...table.rows].map((item) => [...item.cells].reduce((sum, { colSpan }) => sum + colSpan, 0)));
      cell.colSpan = Math.max(1, columns - spanning.reduce((sum, { colSpan }) => sum + colSpan, 0));
      Object.assign(cell.style, { height: size(space), padding: '0', borderLeftStyle: 'hidden', borderRightStyle: 'hidden' });
      for (const wide of spanning) {
        wide.dataset.wordSpan ??= wide.rowSpan;
        wide.rowSpan += 1;
      }
      element.before(row, ...heads.map((head) => {
        const copy = head.cloneNode(true);
        copy.setAttribute(ADDED, '');
        for (const numbered of copy.querySelectorAll(`[${PARAGRAPH_ATTRIBUTE}]`)) numbered.removeAttribute(PARAGRAPH_ATTRIBUTE);
        return copy;
      }));
    }
  }
  page.dataset.wordFlow = page.style.minHeight;
  const last = flow.sheets.at(-1);
  page.style.minHeight = size(last.top + last.height);
  page.prepend(...flow.sheets.map(({ top, height }) => added('i', SHEET, { top: size(top), height: size(height), backgroundColor })));
  const white = backgroundColor || '#fff';
  page.append(...flow.strips.flatMap(({ top, bottom, paper, next, left, width, shaded }) => {
    const background = `linear-gradient(${white} ${size(paper - top)}, ${GAP_COLOR} 0 ${size(next - top)}, ${white} 0)`;
    const strip = (from, wide) => added('i', 'ace-word-strip', { top: size(top), height: size(bottom - top), left: size(from), width: size(wide), background });
    return shaded ? [strip(left, width)] : [strip(left - LINE_COVER, LINE_COVER * 2), strip(left + width - LINE_COVER, LINE_COVER * 2)];
  }), ...flow.strips.map(({ top, bottom, left, width, line }) => (
    added('i', 'ace-word-strip', { top: size(top), height: size(bottom - top), left: size(left), width: size(width), borderTop: line, borderBottom: line }))));
}

// 把 content 放进 holder 并断页。shown 是里面正显示着的同一个文件的旧内容,没变的段落接着用。
// 第一次打开长文档时先放前几页,其余的随后接上,接完以后调用 onFilled。
export function placeWord(holder, content, shown, onFilled) {
  if (shown?.host.parentNode === holder && canPatch(shown, content)) {
    withoutWatching(shown, () => {
      clear(shown.host);
      patchWord(shown, content);
    });
  } else if (holder.firstChild !== content.host) {
    if (content.rest) content.fresh?.push(...takeBack(content)); // 上次没接完就切走了
    else if (!shown && !content.lined) content.rest = holdBack(content);
    if (shown) shown.rest = null;
    holder.replaceChildren(content.host);
  }
  const ready = layoutWord(content);
  if (content.rest) {
    fillWord(content, (count) => withoutWatching(content, () => addBlocks(content, count)), () => {
      if (content.host.isConnected && layoutWord(content)) onFilled();
    });
  }
  return ready;
}

function addBlocks(content, count) {
  const { host, marks } = content;
  const blocks = takeBack(content, count);
  if (!content.lined) return; // 面板还没展开,展开时整篇一起排
  if (host.checkVisibility()) {
    setLines(blocks, marks);
    sizeShapes(blocks);
    host.getBoundingClientRect(); // 现在就排好版,才知道这一段用了多久
  } else content.fresh.push(...blocks);
}

// 内容已经放进页面以后调用。返回 false 表示现在量不出大小(面板没展开)。
export function layoutWord(content) {
  if (!content.host.querySelector(PAGE)?.getBoundingClientRect().width) return false;
  withoutWatching(content, () => arrange(content));
  watchWord(content);
  return true;
}

// 旧式的形状和文本框:库在下一帧才量大小,那时多半还没放进页面,量出来是 0。
const UNSIZED = 'svg:not([width]), svg[width="0"][height="0"]';
function sizeShapes(blocks) {
  const shapes = blocks.flatMap((block) => [...block.querySelectorAll(UNSIZED)]).filter(({ firstElementChild: shape }) => shape?.getBBox);
  for (const shape of shapes) for (const name of ['width', 'height']) shape.removeAttribute(name);
  const boxes = shapes.map(({ firstElementChild }) => firstElementChild.getBBox());
  shapes.forEach((shape, index) => {
    const { x, y, width, height } = boxes[index];
    shape.setAttribute('width', String(Math.ceil(x + width)));
    shape.setAttribute('height', String(Math.ceil(y + height)));
  });
}

// 备用的页眉页脚也定行高,换上去以后与原来那份一样高,再断一次页结果才相同。它们不在页面上,借一页放一下。
function lineRunning({ host, running, marks }) {
  const spare = running.flatMap(Object.values).flatMap(Object.values).filter(Boolean);
  if (!spare.length) return;
  const page = host.querySelector(PAGE).cloneNode(false);
  page.append(...spare);
  host.querySelector(PAGE).after(page);
  setLines(spare, marks);
  page.remove();
}

function arrange(content) {
  const { host, marks, fresh = [host] } = content; // fresh 是还没定过行高的几块
  const holder = host.closest('.ace-word-holder')?.style; // 放大缩小的那一层(useWordZoom.js)
  const transform = holder?.transform;
  if (holder) holder.transform = 'none'; // 按原大量,断页的位置与正看着的缩放无关
  if (!content.lined) lineRunning(content);
  if (fresh.length) {
    setLines(fresh, marks);
    sizeShapes(fresh);
  }
  Object.assign(content, { fresh: [], lined: true });
  clear(host);
  const plans = [...host.querySelectorAll(PAGE)].map((page) => measure(page) ?? { page });
  plans.filter(({ flow }) => flow).forEach(write);
  if (content.running?.length) {
    placeRunning(plans.map(({ page, flow }) => ({ page, sheets: flow?.sheets ?? [{ top: 0, height: page.getBoundingClientRect().height }], covered: !!flow?.strips.length })), content, { markAdded, size });
  }
  // 还没接完的那几页:接上去的先不露出来。
  for (const [article] of content.rest ?? []) article.parentElement.style.maxHeight = article.parentElement.style.minHeight;
  if (holder) holder.transform = transform;
}

// 选中的几行字各自的位置,不算换页撑开的那一段。
export function textRects(range) {
  const { commonAncestorContainer: node } = range;
  const gaps = [...(node.nodeType === 1 ? node : node.parentElement).querySelectorAll(`.${GAP}`)].map((gap) => gap.getBoundingClientRect());
  return [...range.getClientRects()].filter((rect) => !gaps.some((gap) => gap.top === rect.top && gap.height === rect.height));
}

// 一整段的位置:跨页的分成上下两块。
export function paragraphRects(paragraph) {
  const box = paragraph.getBoundingClientRect();
  const rects = [];
  let { top } = box;
  for (const gap of paragraph.querySelectorAll(`.${GAP}`)) {
    const { top: end, bottom } = gap.getBoundingClientRect();
    rects.push(new DOMRect(box.left, top, box.width, end - top));
    top = bottom;
  }
  return [...rects, new DOMRect(box.left, top, box.width, box.bottom - top)];
}
