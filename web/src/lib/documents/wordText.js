// 让预览里画出来的一段能就地改(docs/documents.md):画出来的内容与文件里的文字逐字对上,再从改过的页面读回文字。
//
// 文件里的写法见 word_text.hpp:U+000B 是段内换行,图片、脚注这些是 [[picture]] 这样的记号。
// 画出来的不是普通文字的元素上记着它代表哪几个字(TOKEN)。对不上的段落不让改,宁可不能改也不改错。
import { GENERATED_ATTRIBUTE, PARAGRAPH_ATTRIBUTE, paragraphElement } from './wordParagraphs.js';

const TOKEN = 'data-document-token';
const DRAWN = 'div,img,svg,canvas,iframe,math,ruby,table';
const LINE_BREAK = '\v';
const SPACE = /[ \t\r\n]/;
const tails = new WeakMap(); // 对上过的段落 → 末尾没有画出来的记号(分页符)

// 画出来的内容,按先后一项一项给:一个字,或一个不是文字的元素。
function* unitsOf(node) {
  for (const child of node.childNodes) {
    if (child.nodeType === 3) {
      for (let offset = 0; offset < child.data.length; offset += 1) yield { node: child, offset, char: child.data[offset] };
    } else if (child.nodeType === 1) {
      const kind = child.localName === 'br' ? 'break' : child.localName === 'wbr' ? 'hyphen'
        : child.matches(DRAWN) || child.hasAttribute(GENERATED_ATTRIBUTE) ? 'object'
          : child.localName === 'span' && !child.attributes.length && child.textContent === '\u2003' ? 'tab' : '';
      if (kind) yield { element: child, kind };
      else yield* unitsOf(child);
    }
  }
}

function markToken(element, token) {
  element.setAttribute(TOKEN, token);
  if (token !== LINE_BREAK) element.setAttribute('contenteditable', 'false');
}

// 把画出来的一段与文件里的文字对上。对上返回 true,以后就能用下面几个函数读写它;对不上时什么都不动。
export function matchParagraph(paragraph, text) {
  if (tails.has(paragraph)) return true;
  const units = [...unitsOf(paragraph)];
  const tokens = text.match(/\[\[[^\]\n]*\]\]|[^]/g) || [];
  const changes = [];
  const dropped = (unit) => { changes.push(() => unit.node.deleteData(unit.offset, 1)); };
  let at = 0;
  let index = 0;
  for (; index < tokens.length; index += 1) {
    const token = tokens[index];
    // Word 不显示的空白(排版用的换行和缩进),预览库照样写进了页面。
    while (units[at]?.char && SPACE.test(units[at].char) && !SPACE.test(token)) dropped(units[at++]);
    const unit = units[at];
    if (token.length > 1 && unit?.char !== '[') {
      if (unit?.kind === 'object' || (token === '[[symbol]]' && unit?.node?.data.length === 1)) {
        const element = unit.element ?? unit.node.parentElement;
        changes.push(() => markToken(element, token));
        at += 1;
        continue;
      }
      break; // 没有画出来的:只有后面什么都没有时才行
    }
    if (token.length > 1) { // 用户就是写了这几个字
      if (![...token].every((char, step) => units[at + step]?.char === char)) return false;
      at += token.length;
      continue;
    }
    if (!unit) return false;
    if (unit.char === token) at += 1;
    else if (unit.char && token === ' ' && SPACE.test(unit.char)) {
      changes.push(() => unit.node.replaceData(unit.offset, 1, ' '));
      at += 1;
    } else if ((unit.kind === 'break' && token === LINE_BREAK) || (unit.kind === 'tab' && token === '\t')) {
      changes.push(() => markToken(unit.element, token));
      at += 1;
    } else if (unit.kind === 'tab' && token === '\u2003') at += 1;
    else if (unit.kind === 'hyphen' && token === '\u2011') {
      changes.push(() => unit.element.replaceWith(token));
      at += 1;
    } else return false;
  }
  const rest = tokens.slice(index);
  if (rest.some((token) => token.length === 1)) return false;
  while (units[at]?.char && SPACE.test(units[at].char)) dropped(units[at++]);
  if (at < units.length) return false;
  changes.reverse().forEach((change) => change()); // 从后往前,前面的位置才不会变
  tails.set(paragraph, rest.join(''));
  return true;
}

// 取第 number 段,对不上就返回 null。
export function matchedParagraph(content, number) {
  const paragraph = paragraphElement(content.host, number);
  const item = content.paragraphs?.[number - 1];
  return paragraph && item && matchParagraph(paragraph, item.text) ? paragraph : null;
}

function* piecesOf(node) {
  for (const child of node.childNodes) {
    if (child.nodeType === 3) yield { node: child, text: child.data.replace(/\n/g, LINE_BREAK) };
    else if (child.nodeType !== 1) continue;
    else if (child.hasAttribute(TOKEN)) yield { element: child, text: child.getAttribute(TOKEN) };
    else if (child.localName === 'br') yield { element: child, text: '' }; // 浏览器自己加的,撑开空行用
    else yield* piecesOf(child);
  }
}

function pieces(paragraph) {
  let start = 0;
  return [...piecesOf(paragraph)].map((piece) => {
    const at = start;
    start += piece.text.length;
    return { ...piece, start: at, end: start };
  });
}

export const readParagraph = (paragraph) => [...piecesOf(paragraph)].map(({ text }) => text).join('') + (tails.get(paragraph) || '');

// 光标能到的最后一个位置。
export const paragraphLength = (paragraph) => pieces(paragraph).at(-1)?.end ?? 0;

const indexOf = (node) => [...node.parentNode.childNodes].indexOf(node);

// 第 offset 个字在页面上的位置。正好在两截文字之间时接在前一截后面。
export function pointAt(paragraph, offset) {
  const all = pieces(paragraph);
  const text = all.find((piece) => piece.node && piece.start <= offset && offset <= piece.end);
  if (text) return [text.node, offset - text.start];
  const element = all.find((piece) => piece.element && offset <= piece.start);
  if (element) return [element.element.parentNode, indexOf(element.element)];
  const last = all.at(-1)?.element;
  return last ? [last.parentNode, indexOf(last) + 1] : [paragraph, paragraph.childNodes.length];
}

// 页面上的一个位置是第几个字。
export function offsetAt(paragraph, node, offset) {
  const range = paragraph.ownerDocument.createRange();
  range.setStart(paragraph, 0);
  range.setEnd(node, offset);
  let count = 0;
  for (const piece of pieces(paragraph)) {
    if (piece.node === node) return piece.start + offset;
    const passed = piece.node ? range.comparePoint(piece.node, piece.node.data.length) <= 0
      : range.comparePoint(piece.element.parentNode, indexOf(piece.element) + 1) <= 0;
    if (!passed) break;
    count = piece.end;
  }
  return count;
}

// 图片、脚注这类去掉就找不回来的东西有几个。
export const objectCount = (paragraph) => paragraph.querySelectorAll(`[${TOKEN}^="[["]`).length;

function fragmentOf(doc, text) {
  const fragment = doc.createDocumentFragment();
  for (const part of text.split(/(\v)/)) {
    if (part === LINE_BREAK) markToken(fragment.appendChild(doc.createElement('br')), part);
    else if (part) fragment.append(part);
  }
  return fragment;
}

// 末尾的换行后面没有东西时看不出多了一行,补一个占位的。
function fillLastLine(paragraph) {
  const all = pieces(paragraph).filter((piece) => piece.text || piece.element);
  if (all.at(-1)?.text === LINE_BREAK && all.at(-1).element) all.at(-1).element.after(paragraph.ownerDocument.createElement('br'));
}

export function replaceText(paragraph, from, to, insert) {
  const range = paragraph.ownerDocument.createRange();
  range.setStart(...pointAt(paragraph, from));
  if (to > from) {
    range.setEnd(...pointAt(paragraph, to));
    range.deleteContents();
  }
  if (insert) {
    const { startContainer: node, startOffset: at } = range;
    if (node.nodeType === 3 && !insert.includes(LINE_BREAK)) node.insertData(at, insert);
    else range.insertNode(fragmentOf(paragraph.ownerDocument, insert));
  }
  fillLastLine(paragraph);
}

const isHighSurrogate = (char) => /[\uD800-\uDBFF]/.test(char || '');

// 把一段改成 text,只动不同的那几个字,其余的格式不变。
export function writeParagraph(paragraph, text) {
  const tail = tails.get(paragraph) || '';
  const next = tail && text.endsWith(tail) ? text.slice(0, -tail.length) : text;
  const now = pieces(paragraph).map((piece) => piece.text).join('');
  if (now === next) return;
  let from = 0;
  while (from < Math.min(now.length, next.length) && now[from] === next[from]) from += 1;
  if (isHighSurrogate(now[from - 1])) from -= 1;
  let same = 0;
  while (same < Math.min(now.length, next.length) - from && now[now.length - 1 - same] === next[next.length - 1 - same]) same += 1;
  if (isHighSurrogate(now[now.length - same - 1])) same -= 1;
  replaceText(paragraph, from, now.length - same, next.slice(from, next.length - same));
}

// 从第 offset 个字起分成两段,返回后一段。className 是标题后面接着写的那一段的样式。
export function splitParagraph(paragraph, offset, className) {
  const range = paragraph.ownerDocument.createRange();
  range.setStart(...pointAt(paragraph, offset));
  range.setEnd(paragraph, paragraph.childNodes.length);
  const rest = range.extractContents();
  const next = paragraph.cloneNode(false);
  for (const name of ['contenteditable', 'spellcheck', 'data-document-idle', PARAGRAPH_ATTRIBUTE, ...(className ? ['style'] : [])]) next.removeAttribute(name);
  if (className) next.className = className;
  else next.append(rest);
  paragraph.after(next);
  tails.set(next, tails.get(paragraph) || '');
  tails.set(paragraph, '');
  fillLastLine(paragraph);
  return next;
}

// 把 second 的内容接到 first 后面。
export function mergeParagraphs(first, second) {
  const last = pieces(first).at(-1);
  if (last?.element && !last.text) last.element.remove();
  first.append(...second.childNodes);
  second.remove();
  tails.set(first, tails.get(second) || '');
}

// 从第 from 段起编号加上 shift。
export function renumberParagraphs(host, from, shift) {
  if (!shift) return;
  for (const paragraph of host.querySelectorAll(`[${PARAGRAPH_ATTRIBUTE}]`)) {
    const number = Number(paragraph.getAttribute(PARAGRAPH_ATTRIBUTE));
    if (number >= from) paragraph.setAttribute(PARAGRAPH_ATTRIBUTE, String(number + shift));
  }
}
