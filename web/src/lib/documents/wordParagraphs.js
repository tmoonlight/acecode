// Word 预览里的段落编号。后台在每段开头放了名字带编号的书签,预览库把它画成带 id 的空 span;
// 这里把编号记到段落元素上再去掉那些 span。编号规则只有后台一份,这里不数。
export const PARAGRAPH_ATTRIBUTE = 'data-document-paragraph';

export function markParagraphs(host, prefix) {
  if (!prefix) return;
  for (const mark of host.querySelectorAll(`span[id^="${prefix}"]`)) {
    const number = Number(mark.id.slice(prefix.length));
    const paragraph = mark.closest('p');
    mark.remove();
    if (paragraph && Number.isInteger(number) && number > 0) paragraph.setAttribute(PARAGRAPH_ATTRIBUTE, String(number));
  }
}

export const paragraphElement = (host, number) => host?.querySelector?.(`[${PARAGRAPH_ATTRIBUTE}="${Number(number)}"]`) || null;

const numberOf = (paragraph) => Number(paragraph?.getAttribute(PARAGRAPH_ATTRIBUTE)) || 0;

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
const paragraphAt = (node) => elementOf(node)?.closest?.(`[${PARAGRAPH_ATTRIBUTE}]`) || null;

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
