// Word 预览重画时只换变了的段落(docs/documents.md)。
//
// 改一段字也要照文件把整篇重画一遍(编号、目录、页数只有整份重画才对),但画出来的几千段里多半一个字都没变。
// 新的一份先在页面外画好,每一块留一份「画出来是什么样」的记录,与正显示着的逐块比:一样的留在原处,只把不一样的换进去。
// 浏览器只用给换进去的几块算样式和排版。对不上的情况(样式表、页眉页脚、脚注、页数变了)就整份换,与以前一样。
import { PARAGRAPH_ATTRIBUTE, numberOf, paragraphsOf } from './wordParagraphs.js';

const PAGE = 'section.ace-docx-preview-doc';
const NUMBER = new RegExp(` ${PARAGRAPH_ATTRIBUTE}="\\d+"`, 'g');
const MAX_COMPARED = 1e6; // 中间不一样的部分太长就不细比了,全换

const prints = new WeakMap(); // 正文的一块、表格的一行 → 刚画好时的样子。之后被动过的就去掉,重画时一定换新的

const shellOf = (element) => element.cloneNode(false).outerHTML;
const htmlOf = (element) => element.outerHTML.replace(NUMBER, ` ${PARAGRAPH_ATTRIBUTE}`);

// 一个元素画出来的样子,不含段落编号:前面多了一段,后面的编号都会变。段落标记的字号这些不在页面上(marks),也算进去。
function printOf(element, marks) {
  if (element.localName === 'table') {
    const rows = [...element.children].map((row) => {
      prints.set(row, printOf(row, marks));
      return prints.get(row);
    });
    return `${shellOf(element)}${rows.join('')}`;
  }
  let print = htmlOf(element);
  if (marks.size) {
    for (const paragraph of paragraphsOf(element)) {
      const mark = marks.get(numberOf(paragraph));
      if (mark) print += JSON.stringify(mark);
    }
  }
  return print;
}

// 画好以后、放进页面以前调用。content.shell 是正文以外的部分,有一点不同就整份换。
export function printWord(content) {
  const { host, marks } = content;
  // 量没量过大小看那一帧来得早晚(wordFlow.js 的 sizeShapes),不算不同。
  for (const shape of host.querySelectorAll('svg[width="0"][height="0"]')) for (const name of ['width', 'height']) shape.removeAttribute(name);
  const shell = [...host.querySelectorAll('style')].map((style) => style.textContent);
  for (const page of host.querySelectorAll(PAGE)) {
    shell.push(shellOf(page));
    for (const part of page.children) {
      shell.push(part.localName === 'article' ? shellOf(part) : htmlOf(part));
      if (part.localName === 'article') for (const block of part.children) prints.set(block, printOf(block, marks));
    }
  }
  content.shell = shell.join('\n');
}

// 用户打字、修改先显示的样子都直接动了页面,动过的块不再是刚画好的样子。
const touched = (host, records) => {
  for (const { target } of records) for (let node = target; node && node !== host; node = node.parentNode) prints.delete(node);
};

// 从这里起记着谁动过页面。
export function watchWord(content) {
  if (content.watch) return;
  const { host } = content;
  content.watch = new MutationObserver((records) => touched(host, records));
  content.watch.observe(host, { subtree: true, childList: true, characterData: true, attributes: true });
}

// 断页、摆页眉也动页面,但不改变每一块的内容,期间的变化不算。
export function withoutWatching({ host, watch }, change) {
  if (watch) touched(host, watch.takeRecords());
  const result = change();
  watch?.takeRecords();
  return result;
}

// 两列里最长的一串相同的(前后相同的部分已经去掉)。返回 [旧的第几个, 新的第几个]。
function commonPairs(before, after) {
  if (before.length * after.length > MAX_COMPARED) return [];
  const width = after.length + 1;
  const best = new Uint32Array((before.length + 1) * width);
  for (let old = before.length - 1; old >= 0; old -= 1) {
    for (let now = after.length - 1; now >= 0; now -= 1) {
      best[old * width + now] = before[old] === after[now] ? best[(old + 1) * width + now + 1] + 1 : Math.max(best[(old + 1) * width + now], best[old * width + now + 1]);
    }
  }
  const pairs = [];
  for (let old = 0, now = 0; old < before.length && now < after.length;) {
    if (before[old] === after[now]) pairs.push([old++, now++]);
    else if (best[(old + 1) * width + now] >= best[old * width + now + 1]) old += 1;
    else now += 1;
  }
  return pairs;
}

// 新的每一项用旧的第几个,没有的是 -1。before 里被动过的是 undefined,与谁都不同。
export function keepUnits(before, after) {
  const kept = new Array(after.length).fill(-1);
  const same = (old, now) => before[old] !== undefined && before[old] === after[now];
  let head = 0;
  while (head < before.length && head < after.length && same(head, head)) kept[head] = head++;
  let [oldEnd, end] = [before.length, after.length];
  while (oldEnd > head && end > head && same(oldEnd - 1, end - 1)) kept[--end] = --oldEnd;
  const middle = before.slice(head, oldEnd).map((print, index) => print ?? index); // 数字不会与文字相等
  for (const [old, now] of commonPairs(middle, after.slice(head, end))) kept[head + now] = head + old;
  return kept;
}

function renumber(old, now) {
  if (numberOf(old) && numberOf(old) === numberOf(now)) return; // 前面的段数没变
  const paragraphs = paragraphsOf(old);
  paragraphsOf(now).forEach((paragraph, index) => {
    if (numberOf(paragraph) !== numberOf(paragraphs[index])) paragraphs[index].setAttribute(PARAGRAPH_ATTRIBUTE, String(numberOf(paragraph)));
  });
}

// 把 now 里的内容换进 old。fresh 收下换进去的块。
function patchUnits(old, now, fresh) {
  const before = [...old.children];
  const after = [...now.children];
  const kept = keepUnits(before.map((unit) => prints.get(unit)), after.map((unit) => prints.get(unit)));
  // 「相同样式的段落间不加间距」要看前后是谁,挨着改动的地方也换新的。
  if (old.localName === 'article') {
    const settled = [...kept];
    kept.forEach((at, index) => {
      const joined = (step) => (settled[index + step] ?? (step < 0 ? -1 : before.length)) === at + step;
      if (at >= 0 && !(joined(-1) && joined(1))) kept[index] = -1;
    });
  }
  const used = new Set(kept);
  // 一张表只改了几格:表留着,只换那几行。
  const spare = before.map((unit, index) => (used.has(index) || unit.localName !== 'table' ? null : unit));
  let place = old.firstChild;
  after.forEach((unit, index) => {
    let stay = kept[index] >= 0 ? before[kept[index]] : null;
    if (stay) renumber(stay, unit);
    else if (unit.localName === 'table') {
      const from = Math.max(-1, ...kept.slice(0, index)) + 1;
      const until = kept.slice(index).find((at) => at >= 0) ?? before.length;
      const table = spare.findIndex((other, at) => other && at >= from && at < until && shellOf(other) === shellOf(unit));
      if (table >= 0) {
        stay = spare[table];
        spare[table] = null;
        kept[index] = table;
        used.add(table);
        const print = prints.get(unit);
        patchUnits(stay, unit, fresh);
        prints.set(stay, print);
      }
    }
    if (!stay) {
      fresh.push(unit);
      old.insertBefore(unit, place);
      return;
    }
    while (place !== stay) {
      const next = place.nextSibling;
      place.remove();
      place = next;
    }
    place = stay.nextSibling;
  });
  while (place) {
    const next = place.nextSibling;
    place.remove();
    place = next;
  }
}

export const canPatch = (shown, next) => !!shown.watch && !shown.rest && shown.shell === next.shell;

// 把正显示着的 shown 换成 next,能留的留在原处。shown 里断页撑开的东西已经去掉了。
export function patchWord(shown, next) {
  const [articles, fresh] = [[...shown.host.querySelectorAll(`${PAGE} > article`)], []];
  [...next.host.querySelectorAll(`${PAGE} > article`)].forEach((article, index) => patchUnits(articles[index], article, fresh));
  Object.assign(next, { host: shown.host, watch: shown.watch, fresh });
}
