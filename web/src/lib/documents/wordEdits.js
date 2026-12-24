// 对 Word 段落的修改:变成后台的指令,先在页面上改成新的样子,以及文件在别处改过时重新找到那几段(documentStore.js 的 apply)。
//
// content.paragraphs 是后台给的每段原文(word_outline),跟着页面一起先改,所以排着队的几次修改编号都对得上。
import { paragraphElement } from './wordParagraphs.js';
import { matchedParagraph, mergeParagraphs, renumberParagraphs, splitParagraph, writeParagraph } from './wordText.js';

export const paragraphPlace = (first, last = first) => (first === last ? `第 ${first} 段` : `第 ${first} 到 ${last} 段`);

const textOf = (content, number) => content.paragraphs[number - 1]?.text;

// 记住几段原来的文字和前后各一段,文件变了以后靠它们重新找到位置。
function anchorOf(content, first, last) {
  const texts = [];
  for (let number = first; number <= last; number += 1) texts.push(textOf(content, number));
  return { first, texts, before: textOf(content, first - 1), after: textOf(content, last + 1) };
}

// 现在在第几段。same 为 false 是位置找到了、文字被别处改过;找不到返回 null。
function locate(content, { first, texts, before, after }) {
  const found = [];
  for (let at = 1; at + texts.length - 1 <= content.paragraphs.length; at += 1) {
    const same = texts.every((text, step) => textOf(content, at + step) === text);
    const beside = (textOf(content, at - 1) === before) + (textOf(content, at + texts.length) === after);
    // 空段落、重复的段落要靠前后两段来认。
    if (same ? beside > 0 || texts.some((text) => text.trim()) : beside === 2) found.push({ at, same, beside });
  }
  found.sort((a, b) => b.same - a.same || b.beside - a.beside || Math.abs(a.at - first) - Math.abs(b.at - first));
  return found[0] ?? null;
}

// build(first) 给出从第 first 段起的指令;rescue 是原来那几段已经找不到时改用的指令。
function makeOp(content, first, last, build, { show, rescue, anchor = anchorOf(content, first, last) } = {}) {
  let found = { at: first };
  const op = {
    moves: true,
    edits: build(first),
    show: show && ((now) => {
      now.complete?.(); // 长文档刚打开,后面的还没接上(wordFill.js)
      if (found) show(now, found.at);
    }),
    place: paragraphPlace(first, last),
    unchanged(now) {
      found = locate(now, anchor);
      if (!found) return false;
      op.edits = build(found.at);
      op.place = paragraphPlace(found.at, found.at + last - first);
      return found.same;
    },
    theirs: (now) => (found && first === last ? textOf(now, found.at) : ''),
    force(now) {
      if (found || !rescue) return;
      op.edits = rescue(Math.min(first, now.paragraphs.length));
      op.show = null;
    },
  };
  return op;
}

// 把一段改成 text。text 里的换行(\n)把它分成几段。
export function setText(content, { paragraph: number, text, anchor }) {
  const lines = text.split('\n');
  const show = (now, paragraph) => {
    const item = now.paragraphs[paragraph - 1];
    const element = matchedParagraph(now, paragraph);
    const follows = lines[0] && (lines[0].startsWith(item.text) || !lines.at(-1)); // 标题末尾回车接着写正文
    const next = follows ? now.styles?.find(({ id }) => id === item.style)?.next : '';
    if (element) {
      writeParagraph(element, lines.join(''));
      renumberParagraphs(now.host, paragraph + 1, lines.length - 1);
      let end = lines.join('').length;
      for (let line = lines.length - 1; line > 0; line -= 1) {
        end -= lines[line].length;
        splitParagraph(element, end, next ? styleClass(next) : '').setAttribute('data-document-paragraph', String(paragraph + line));
      }
    }
    now.paragraphs.splice(paragraph - 1, 1, ...lines.map((line, at) => ({ ...item, text: line, ...(at && next ? { style: next } : {}) })));
  };
  return makeOp(content, number, number, (at) => [{ action: 'set_text', paragraph: at, text }], {
    show, anchor, rescue: (last) => [{ action: 'insert_paragraphs', after: last, text }],
  });
}

// 预览库给段落样式起的类名。
const styleClass = (style) => `ace-docx-preview-doc_${style.replace(/[ .]+/g, '-').replace(/&+/g, 'and').toLowerCase()}`;

// 把第 second 段接到前一段末尾。typed 是其中正在改的那一段:{ paragraph, text }。
export function joinParagraph(content, second, typed = null) {
  const show = (now, first) => {
    const number = first + 1;
    const [above, below] = [matchedParagraph(now, first), matchedParagraph(now, number)];
    const [previous, item] = now.paragraphs.slice(first - 1, number)
      .map((entry, at) => (typed?.paragraph === second - 1 + at ? { ...entry, text: typed.text } : entry));
    if (above && below) {
      if (previous.text) mergeParagraphs(above, below);
      else above.remove();
      renumberParagraphs(now.host, number, -1);
    }
    now.paragraphs.splice(first - 1, 2, previous.text ? { ...previous, text: previous.text + item.text } : item);
  };
  return makeOp(content, second - 1, second, (at) => [
    ...(typed ? [{ action: 'set_text', paragraph: at + typed.paragraph - second + 1, text: typed.text }] : []),
    { action: 'join_paragraph', paragraph: at + 1 },
  ], { show });
}

// 删掉从第 first 段第 start 个字到第 last 段第 end 个字。whole 是连最后一段的段落标记一起选中了。
export function removeText(content, { first, last, start, end, whole }) {
  const head = textOf(content, first).slice(0, start);
  const tail = textOf(content, last).slice(end);
  return makeOp(content, first, last, (at) => {
    const to = at + last - first;
    if (whole && !head) return [{ action: 'delete_paragraphs', paragraph: at, to }];
    return [
      { action: 'set_text', paragraph: at, text: head },
      { action: 'set_text', paragraph: to, text: tail },
      ...(last - first > 1 ? [{ action: 'delete_paragraphs', paragraph: at + 1, to: to - 1 }] : []),
      { action: 'join_paragraph', paragraph: to },
    ];
  });
}

// 改格式、改样式。target 是选中的地方:{ paragraph, to, match, start }(wordTarget)。
export function formatText(content, { paragraph, to = paragraph, ...rest }, change) {
  return makeOp(content, paragraph, to, (at) => [{ ...change, paragraph: at, to: at + to - paragraph, ...(change.action === 'format' ? rest : {}) }]);
}

// 一次改几段。edits 里的段落编号都按 content 写,文件在别处变过时一起挪。
export function rewriteParagraphs(content, first, last, edits) {
  const moved = (edit, by) => Object.fromEntries(Object.entries(edit)
    .map(([key, value]) => [key, ['paragraph', 'to', 'after', 'before'].includes(key) ? value + by : value]));
  return makeOp(content, first, last, (at) => edits.map((edit) => moved(edit, at - first)));
}

// 打开着的输入框在新内容里是第几段。找不到、或者打了字而原文被别处改过时返回 null。
export function relocateInput(content, input, typing) {
  const found = locate(content, input.anchor);
  if (!found) return null;
  const { at, same } = found;
  if (!typing) return content.paragraphs[at - 1].locked ? null : { ...input, ...inputFor(content, at, input.caret) };
  return same ? { ...input, paragraph: at, anchor: anchorOf(content, at, at) } : null;
}

export const inputFor = (content, paragraph, caret) => ({
  paragraph, caret, original: textOf(content, paragraph), text: textOf(content, paragraph), anchor: anchorOf(content, paragraph, paragraph),
});

// 这一段不能改的原因;能改时返回空串。
export function lockedReason(content, number) {
  const item = content.paragraphs?.[number - 1];
  if (content.restricted) return '这个文件限制了编辑，请先在 Word 里停止保护';
  if (!item || !paragraphElement(content.host, number)) return '页眉、页脚和文本框请在 Word 里修改';
  if (item.locked === 'revision') return '这一段有修订，请先在 Word 里接受或拒绝';
  if (item.locked === 'equation') return '这一段有公式，请在 Word 里修改';
  if (item.locked) return '这一段有 Word 自动填写或锁定的内容';
  return matchedParagraph(content, number) ? '' : '这一段在预览里显示不全，请在 Word 里修改';
}
