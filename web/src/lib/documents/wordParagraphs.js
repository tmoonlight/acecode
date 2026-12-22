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

// ---- 批注的位置 ------------------------------------------------------------------
//
// 画出来的空白与文件里的写法不同,所以批注的位置两边都只数看得见的字(后台是 comments.cpp 的 visible_characters)。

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

const unitsText = (units) => units.map(({ node, offset }) => node.data[offset]).join('');

// 选中的文字对应的新批注。选区不在编了号的段落里时返回 null。
// texts 是首尾两段的文字,文件在别处改过之后靠它们重新找到位置。
export function wordCommentDraft(range) {
  const place = wordSelection(range);
  if (!place) return null;
  const host = paragraphAt(range.startContainer).getRootNode();
  const inside = ({ node, offset }) => range.comparePoint(node, offset) === 0 && range.comparePoint(node, offset + 1) === 0;
  const texts = [];
  let match = '';
  let total = 0;
  let start = 0;
  let end = 0;
  for (let number = place.first; number <= place.last; number += 1) {
    const paragraph = paragraphElement(host, number);
    const units = paragraph ? visibleUnits(paragraph) : [];
    if (number === place.first || number === place.last) texts.push(unitsText(units));
    total += units.length;
    const selected = units.map((unit, index) => (inside(unit) ? index : -1)).filter((index) => index >= 0);
    if (!selected.length) continue;
    if (!match && number === place.first) [start] = selected;
    if (number === place.last) end = selected.at(-1) + 1;
    match += unitsText(selected.map((index) => units[index]));
  }
  const whole = !match || match.length === total; // 选了整段,或者只选中了图片
  return {
    edit: {
      action: 'add_comment', paragraph: place.first, ...(place.last > place.first ? { to: place.last } : {}), ...(whole ? {} : { match, start }),
    },
    end: whole ? Infinity : end,
    texts,
  };
}

// 正在写的批注现在指着哪里,写法与后台给的批注相同。
export const draftSpot = ({ edit, end }) => ({ first: edit.paragraph, last: edit.to ?? edit.paragraph, start: edit.start ?? 0, end, quote: edit.match ?? '' });

// 换了内容之后,正在写的批注指的那几段现在是第几段;文字已经变了时返回 null。
export function relocateWordDraft(host, draft) {
  const { paragraph, to = paragraph } = draft.edit;
  const texts = new Map([...host.querySelectorAll(`[${PARAGRAPH_ATTRIBUTE}]`)].map((element) => [numberOf(element), unitsText(visibleUnits(element))]));
  const found = [...texts.keys()].filter((number) => texts.get(number) === draft.texts[0] && texts.get(number + to - paragraph) === draft.texts.at(-1))
    .sort((a, b) => Math.abs(a - paragraph) - Math.abs(b - paragraph));
  if (!found.length) return null;
  return { ...draft, edit: { ...draft.edit, paragraph: found[0], ...(draft.edit.to ? { to: found[0] + to - paragraph } : {}) } };
}

// 批注的文字从一段的第几位到第几位。数出来的位置上不是被批的那几个字时按原文去找,还找不到就整段。
export function quotedSpan(text, start, end, quote) {
  const wanted = String(quote || '').replace(/…$/, '').replace(/\s/g, '');
  if (!wanted || text.startsWith(wanted, start)) return [start, Math.min(end, text.length)];
  const at = text.indexOf(wanted);
  if (at < 0 || text.includes(wanted, at + 1)) return [0, text.length];
  return [at, Math.min(at + Math.max(end - start, wanted.length), text.length)];
}

const MAX_COMMENTED_PARAGRAPHS = 60;

// 一条批注在预览里对应的范围。
export function commentRanges(host, { first, last, start, end, quote }) {
  const ranges = [];
  for (let number = first; number && number <= Math.min(last, first + MAX_COMMENTED_PARAGRAPHS); number += 1) {
    const paragraph = paragraphElement(host, number);
    if (!paragraph) continue;
    const range = paragraph.ownerDocument.createRange();
    const units = visibleUnits(paragraph);
    let from = number === first ? start : 0;
    let to = number === last ? end : units.length;
    if (first === last) [from, to] = quotedSpan(unitsText(units), start, end, quote);
    from = Math.min(from, units.length - 1);
    to = Math.min(Math.max(to, from + 1), units.length); // 批在一个点上的,标出旁边那个字
    if (from < 0) {
      range.selectNode(paragraph); // 没有字的段落
    } else {
      range.setStart(units[from].node, units[from].offset);
      range.setEnd(units[to - 1].node, units[to - 1].offset + 1);
    }
    ranges.push(range);
  }
  return ranges;
}
