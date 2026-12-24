// Word 预览的行高。预览库把「单倍行距」写成字号的一倍,而 Word 说的一倍是字体自己的行高:西文字体约 1.15~1.25,
// 中文字体是上下伸部再乘 1.3。照库的写法画出来比 Word 挤三成,也没法知道一页排得下多少行。
// 规则是拿真 Word 逐个字体、字号量出来的(docs/documents.md)。
import { numberOf, paragraphsOf } from './wordParagraphs.js';

const LINE_VALUE = '--ace-word-line'; // 样式里的行距
const LINE_ATTRIBUTE = 'data-word-line'; // 段落自己的行距
const CLOSE_VALUE = '--ace-word-close'; // 样式里的「在相同样式的段落间不添加空格」
const GRID_ATTRIBUTE = 'data-word-grid'; // 文档网格的行高(磅)、每个字加的宽度(磅)
const CJK = /[\u2e80-\u9fff\uf900-\ufaff\ufe30-\ufe4f\uff00-\uffef]/;
const EAST_ASIAN_LEADING = 1.3;
const LINKED_RATIO = 1.3; // 指定的字体里没有中文字:Word 换成宋体
const MISSING_RATIO = 1.716; // 没装指定的中文字体,或者根本没指定:Word 换成微软雅黑
const PX_PER_PT = 96 / 72;

// 库写的行距:多倍 '1.50',最小值 'calc(100% + 12pt)',固定值 '20pt'。
function lineRule(values) {
  const value = values?.['line-height'];
  if (value == null) return '';
  delete values['line-height'];
  const least = /^calc\(100% \+ (.+)pt\)$/.exec(value);
  if (least) return `least ${least[1]}`;
  if (!/pt$/.test(value)) return `auto ${value}`;
  delete values['min-height'];
  return `exact ${parseFloat(value)}`;
}

const child = (element, name) => [...element?.children ?? []].find((item) => item.localName === name);
const attribute = (element, name) => element?.getAttributeNS(element.namespaceURI, name);
// 开关项:没写是 undefined,写了不带值就是开。
const toggle = (properties, name) => {
  const element = child(properties, name);
  return element ? !/^(0|false|off)$/.test(attribute(element, 'val') ?? '') : undefined;
};

function* paragraphsIn(blocks) {
  for (const block of blocks ?? []) {
    if (block.type === 'paragraph') yield block;
    yield* paragraphsIn(block.children);
  }
}

// 画之前:把行距和文档网格记到段落上,等放进页面、知道用的是什么字体以后再算。blocks 是正文里的每一块和它所在的节。
export function recordLines({ documentPart, stylesPart, settingsPart }, blocks) {
  const written = new Map([...stylesPart?._xmlDocument.getElementsByTagNameNS('*', 'style') ?? []].map((style) => [attribute(style, 'styleId'), child(style, 'pPr')]));
  for (const style of stylesPart?.styles ?? []) {
    for (const { values } of style.styles) {
      const rule = lineRule(values);
      if (rule) values[LINE_VALUE] = rule;
    }
    const close = toggle(written.get(style.id), 'contextualSpacing');
    if (close === undefined) continue;
    const own = style.styles.find(({ target }) => target === 'p') ?? style.styles[style.styles.push({ target: 'p', values: {} }) - 1];
    own.values[CLOSE_VALUE] = close ? 'close' : 'apart';
  }
  const grids = [...documentPart._xmlDocument.getElementsByTagNameNS('*', 'sectPr')].filter((item) => item.parentNode.localName !== 'sectPrChange').map((section) => {
    const grid = child(section, 'docGrid');
    const type = attribute(grid, 'type');
    const pitch = Number(attribute(grid, 'linePitch')) / 20;
    if (!pitch || !/^(lines|linesAndChars|snapToChars)$/.test(type)) return '';
    return `${pitch} ${type === 'lines' ? 0 : (Number(attribute(grid, 'charSpace')) || 0) / 4096}`;
  });
  const inTables = settingsPart?._xmlDocument.getElementsByTagNameNS('*', 'adjustLineHeightInTable').length > 0;
  for (const { block, section } of blocks) {
    if (grids[section] && (block.type === 'paragraph' || inTables)) block.cssStyle = { ...block.cssStyle, [`$${GRID_ATTRIBUTE}`]: grids[section] };
    for (const paragraph of paragraphsIn([block])) {
      const rule = lineRule(paragraph.cssStyle);
      if (rule) paragraph.cssStyle[`$${LINE_ATTRIBUTE}`] = rule;
    }
  }
}

// 段落标记自己的字号(空段落的高度由它定)、「不对齐网格」和「相同样式间不加间距」,库都不读。按段落编号记。
export function paragraphMarks({ documentPart }, prefix) {
  const marks = new Map();
  if (!prefix) return marks;
  for (const bookmark of documentPart._xmlDocument.getElementsByTagNameNS('*', 'bookmarkStart')) {
    const name = attribute(bookmark, 'name') ?? '';
    const number = Number(name.slice(prefix.length));
    if (!name.startsWith(prefix) || !number) continue;
    const properties = child(bookmark.parentNode, 'pPr');
    const size = Number(attribute(child(child(properties, 'rPr'), 'sz'), 'val')) / 2;
    const free = toggle(properties, 'snapToGrid') === false;
    const close = toggle(properties, 'contextualSpacing');
    if (size || free || close !== undefined) marks.set(number, { size, free, close });
  }
  return marks;
}

const ratios = new Map();
let canvas = null;

function metrics(family, text) {
  canvas ??= document.createElement('canvas').getContext('2d');
  canvas.font = `200px ${family}`;
  return canvas.measureText(text);
}

const NO_FONT = '"no such font"';
const HAN = String.fromCodePoint(0x56fd); // 拿来量中文字的一个字,不是界面文案
const drawn = ({ actualBoundingBoxAscent: a, actualBoundingBoxDescent: d, actualBoundingBoxLeft: l, actualBoundingBoxRight: r }) => [a, d, l, r].join();

// 这个字体自己有没有中文字。没有时浏览器会拿别的字体来画,画出来的样子就和「没有这个字体」一样。
const hasEastAsian = (family) => /yahei|雅黑|jhenghei|正黑/i.test(family) || drawn(metrics(family, HAN)) !== drawn(metrics(NO_FONT, HAN));
const installed = (family) => drawn(metrics(family, 'Agxy')) !== drawn(metrics(NO_FONT, 'Agxy'));

function naturalRatio(family) {
  const probe = document.createElement('div');
  probe.style.cssText = `position:absolute;visibility:hidden;font:200px ${family};line-height:normal`;
  probe.textContent = 'Ag';
  document.body.append(probe);
  const { height } = probe.getBoundingClientRect();
  probe.remove();
  return height / 200;
}

// 一倍行距是字号的几倍。
function lineRatio(families, eastAsian) {
  const key = `${eastAsian}|${families}`;
  if (!ratios.has(key)) {
    const list = families.split(/,\s*/);
    const boxed = (family) => {
      const { fontBoundingBoxAscent, fontBoundingBoxDescent } = metrics(family, HAN);
      return (fontBoundingBoxAscent + fontBoundingBoxDescent) / 200 * EAST_ASIAN_LEADING;
    };
    const own = list.find(hasEastAsian);
    const instead = list.length > 1 && installed(list.at(-1)) ? LINKED_RATIO : MISSING_RATIO;
    ratios.set(key, eastAsian ? (own ? boxed(own) : instead) : own === list[0] ? boxed(own) : naturalRatio(families));
  }
  return ratios.get(key);
}

// 段里最高的字:字号和一倍行距的高度(像素)。
function tallest(paragraph, mark) {
  const walker = document.createTreeWalker(paragraph, NodeFilter.SHOW_TEXT);
  let best = null;
  let last = null;
  for (let node = walker.nextNode(); node; node = walker.nextNode()) {
    if (!node.data.trim() || (last?.parent === node.parentElement && last.eastAsian)) continue;
    const { fontFamily, fontSize } = getComputedStyle(node.parentElement);
    const size = parseFloat(fontSize);
    const eastAsian = CJK.test(node.data);
    last = { parent: node.parentElement, eastAsian };
    const height = size * Math.max(lineRatio(fontFamily, eastAsian), eastAsian && /[a-z0-9]/i.test(node.data) ? lineRatio(fontFamily, false) : 0);
    if (!best || height > best.height) best = { size, height };
  }
  if (best) return best;
  const { fontFamily, fontSize } = getComputedStyle(paragraph);
  const size = mark?.size ? mark.size * PX_PER_PT : parseFloat(fontSize);
  return { size, height: size * lineRatio(fontFamily, false) };
}

export function wordLineHeight([kind, amount], height, pitch) {
  if (kind === 'exact') return amount * PX_PER_PT;
  const snapped = pitch ? Math.ceil(height / pitch - 0.01) * pitch : height;
  if (kind === 'least') return Math.max(amount * PX_PER_PT, snapped);
  return pitch ? Math.max(amount * pitch, snapped) : amount * height;
}

const styleOf = (paragraph) => [...paragraph.classList].find((name) => name.startsWith('ace-docx-preview-doc_'));

// 放进页面以后:照 Word 的算法给 blocks 里的每一段定行高和段间距。先全部读完再写,只引起一次重排。
export function setLines(blocks, marks) {
  const paragraphs = blocks.flatMap(paragraphsOf);
  // 前面定过行高的一段,后面刚接上了别的,段间距要再看一次。
  const before = blocks.map((block) => block.previousElementSibling).filter((block) => block?.localName === 'p');
  const touching = [...new Set([...before, ...paragraphs])].filter((paragraph) => {
    const { close = getComputedStyle(paragraph).getPropertyValue(CLOSE_VALUE).trim() === 'close' } = marks.get(numberOf(paragraph)) ?? {};
    return close;
  }).map((paragraph) => ['previous', 'next'].map((side) => {
    const other = paragraph[`${side}ElementSibling`];
    return other?.localName === 'p' && styleOf(other) === styleOf(paragraph);
  }).concat(paragraph));
  const writes = paragraphs.map((paragraph) => {
    const mark = marks.get(numberOf(paragraph));
    const written = paragraph.getAttribute(LINE_ATTRIBUTE) || getComputedStyle(paragraph).getPropertyValue(LINE_VALUE).trim() || 'auto 1';
    const [kind, amount] = written.split(' ');
    const [pitch, extra] = mark?.free ? [0, 0] : (paragraph.closest(`[${GRID_ATTRIBUTE}]`)?.getAttribute(GRID_ATTRIBUTE) ?? '0 0').split(' ').map((value) => value * PX_PER_PT);
    const { size, height } = tallest(paragraph, mark);
    return { paragraph, size, extra, line: wordLineHeight([kind, Number(amount)], height, pitch), fixed: kind === 'exact' || pitch > 0 };
  });
  for (const [above, below, paragraph] of touching) {
    if (above) paragraph.style.marginTop = '0';
    if (below) paragraph.style.marginBottom = '0';
  }
  for (const { paragraph, size, extra, line, fixed } of writes) {
    paragraph.style.fontSize = `${size}px`;
    paragraph.style.lineHeight = fixed ? `${line}px` : String(line / size);
    paragraph.style.minHeight = `${line}px`;
    if (extra) paragraph.style.letterSpacing = `${extra}px`;
  }
}
