// Word 预览里的段落编号。后台在每段开头放了名字带编号的书签,预览库把它画成带 id 的空 span;
// 这里把编号记到段落元素上再去掉那些 span。编号规则只有后台一份,这里不数。
export const PARAGRAPH_ATTRIBUTE = 'data-document-paragraph';
export const GENERATED_ATTRIBUTE = 'data-document-generated'; // 预览库自己加的字(脚注、尾注的序号),原文里没有

export function markParagraphs(host, prefix) {
  if (!prefix) return;
  for (const mark of host.querySelectorAll(`span[id^="${prefix}"]`)) {
    const name = mark.id.slice(prefix.length);
    const number = Number(name);
    const paragraph = mark.closest('p');
    if (name.startsWith('r')) {
      [...mark.nextElementSibling?.querySelectorAll('sup') ?? []].findLast((sup) => !sup.firstElementChild)?.setAttribute(GENERATED_ATTRIBUTE, '');
    }
    mark.remove();
    if (paragraph && Number.isInteger(number) && number > 0) paragraph.setAttribute(PARAGRAPH_ATTRIBUTE, String(number));
  }
}

export const paragraphElement = (host, number) => host?.querySelector?.(`[${PARAGRAPH_ATTRIBUTE}="${Number(number)}"]`) || null;

// 一块里的全部段落,连它自己和文本框里的。
export const paragraphsOf = (block) => [...(block.localName === 'p' ? [block] : []), ...block.querySelectorAll('p')];

export const numberOf = (paragraph) => Number(paragraph?.getAttribute(PARAGRAPH_ATTRIBUTE)) || 0;

// 一段画出来的文字。
export const paragraphText = (paragraph) => paragraph.textContent;

// 画出来的文字与后台给的原文是不是同一段。空白和公式、脚注这类记号两边写法不同,不比。
const comparable = (text) => String(text || '').replace(/\[\[[^\]]*\]\]/g, '').replace(/\s+/gu, '');
export const sameParagraphText = (rendered, original) => comparable(rendered) === comparable(original);

// 写法与 docx_read 相同,模型可以直接拿去用。
export const wordPlace = ({ first, last }) => (first === last ? `paragraph ${first}` : `paragraphs ${first}-${last}`);
export function parseWordPlace(place) {
  const match = /^paragraphs? (\d+)(?:-(\d+))?$/.exec(String(place || ''));
  return match ? { first: Number(match[1]), last: Number(match[2] || match[1]) } : null;
}

const elementOf = (node) => (node?.nodeType === 1 ? node : node?.parentElement);
export const paragraphAt = (node) => elementOf(node)?.closest?.(`[${PARAGRAPH_ATTRIBUTE}]`) || null;

function textLength(paragraph, node, offset) {
  const range = paragraph.ownerDocument.createRange();
  range.selectNodeContents(paragraph);
  range.setEnd(node, offset);
  return range.toString().length;
}

// 选中的文字在第几段到第几段,以及只选了一段时在段内的位置。两头有一头不在编了号的段落里就返回 null:
// 页眉、文本框里的文字没有编号,宁可不写也不猜。
export function wordSelection(range) {
  let first = paragraphAt(range?.startContainer);
  let last = paragraphAt(range?.endContainer);
  if (!first || !last) return null;
  const start = textLength(first, range.startContainer, range.startOffset);
  let end = textLength(last, range.endContainer, range.endOffset);
  const paragraphs = [...first.getRootNode().querySelectorAll(`[${PARAGRAPH_ATTRIBUTE}]`)];
  const at = (paragraph) => paragraphs.indexOf(paragraph);
  // 三击选中一段时,浏览器把终点放在下一段开头;拖到上一段末尾也一样。
  if (last !== first && end === 0) {
    last = paragraphs[at(last) - 1];
    end = last.textContent.length;
  }
  if (last !== first && start === first.textContent.length && first.textContent) first = paragraphs[at(first) + 1];
  const place = { first: numberOf(first), last: numberOf(last) };
  if (first === last) {
    const from = first === paragraphAt(range.startContainer) ? start : 0;
    if (end > from) Object.assign(place, { start: from, end });
  }
  return place;
}

// 段落内第 start 到 end 个字对应的范围。
export function rangeInParagraph(paragraph, start, end) {
  const doc = paragraph.ownerDocument;
  const walker = doc.createTreeWalker(paragraph, 4 /* SHOW_TEXT */);
  const range = doc.createRange();
  let passed = 0;
  let started = false;
  for (let node = walker.nextNode(); node; node = walker.nextNode()) {
    const next = passed + node.data.length;
    if (!started && start < next) {
      range.setStart(node, start - passed);
      started = true;
    }
    if (started && end <= next) {
      range.setEnd(node, end - passed);
      return range;
    }
    passed = next;
  }
  return null;
}

// ---- 选中的文字交给修改指令 ----------------------------------------------------------
//
// 画出来的空白与文件里的写法不同,所以位置两边都只数看得见的字(后台是 word_text.cpp 的 visible_characters)。

// 一段里看得见的字,按 UTF-16 一位一项。预览库加的序号、段落里文本框的字不算。
function visibleUnits(paragraph) {
  const walker = paragraph.ownerDocument.createTreeWalker(paragraph, 4 /* SHOW_TEXT */);
  const units = [];
  for (let node = walker.nextNode(); node; node = walker.nextNode()) {
    const parent = node.parentElement;
    if (parent.closest('p') !== paragraph || parent.closest(`[${GENERATED_ATTRIBUTE}]`)) continue;
    for (let offset = 0; offset < node.data.length; offset += 1) if (/\S/.test(node.data[offset])) units.push({ node, offset });
  }
  return units;
}

// 选中的文字:{ paragraph, to, match, start }。match 是选中的看得见的字,start 是它在第一段里从第几个字开始;
// 选了整段或者只选中图片时不写这两样。选区不在编了号的段落里时返回 null。
export function wordTarget(range) {
  const place = wordSelection(range);
  if (!place) return null;
  const host = paragraphAt(range.startContainer).getRootNode();
  const inside = ({ node, offset }) => range.comparePoint(node, offset) === 0 && range.comparePoint(node, offset + 1) === 0;
  let match = '';
  let total = 0;
  let start = 0;
  for (let number = place.first; number <= place.last; number += 1) {
    const paragraph = paragraphElement(host, number);
    const units = paragraph ? visibleUnits(paragraph) : [];
    total += units.length;
    const selected = units.map((unit, index) => (inside(unit) ? index : -1)).filter((index) => index >= 0);
    if (!selected.length) continue;
    if (!match && number === place.first) [start] = selected;
    match += selected.map((index) => units[index].node.data[units[index].offset]).join('');
  }
  return {
    paragraph: place.first, ...(place.last > place.first ? { to: place.last } : {}), ...(!match || match.length === total ? {} : { match, start }),
  };
}
