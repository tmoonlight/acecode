// 打开很长的 Word 时先显示前几页(docs/documents.md)。整篇一起放进页面,浏览器要把几千段的样式和排版一口气算完,
// 这期间什么都看不见、也点不动。这里先只留开头够看的一截,其余的每次接上一小段,中间让出来给滚动和点击;
// 全部接上以后整篇再断一次页。开头那几页的断法与后面有什么无关,接上以后不会跳。
import { paragraphsOf } from './wordParagraphs.js';

const FIRST = 150; // 先显示这么多段,三四页
const SLICE_MS = 12; // 每次占用多久

// 把后面的取下来,返回 [正文, 取下来的块][];不长的返回 null。
export function holdBack({ host }) {
  let left = FIRST;
  const rest = [];
  for (const article of host.querySelectorAll('section.ace-docx-preview-doc > article')) {
    const blocks = [...article.children];
    const cut = blocks.findIndex((block) => {
      if (left <= 0) return true;
      left -= paragraphsOf(block).length;
      return false;
    });
    if (cut >= 0) rest.push([article, blocks.slice(cut)]);
  }
  if (!rest.length) return null;
  rest.forEach(([, blocks]) => blocks.forEach((block) => block.remove()));
  return rest;
}

// 接上大约 count 段,返回接上的块。全部接完以后 content.rest 是 null。
export function takeBack(content, count = Infinity) {
  const taken = [];
  while (count > 0 && content.rest) {
    const [article, blocks] = content.rest[0];
    let size = 0;
    while (size < blocks.length && count > 0) count -= paragraphsOf(blocks[size++]).length || 1;
    const slice = blocks.splice(0, size);
    article.append(...slice);
    taken.push(...slice);
    if (!blocks.length) content.rest.shift();
    if (!content.rest.length) content.rest = null;
  }
  return taken;
}

// 一小段一小段接上。add(count) 接一段并排好版,finish() 在全部接上以后调用。
// content.complete 是马上接完:要给后面的段落重排编号时(wordEdits.js),它们得都在页面上。
export function fillWord(content, add, finish) {
  let count = 60;
  content.complete = () => {
    if (!content.rest) return;
    add(Infinity);
    finish();
  };
  const step = () => {
    if (!content.rest) return; // 换成别的内容了,或者已经一次接完
    if (!content.host.isConnected) count = Infinity; // 不在页面上,接上不费事
    const started = performance.now();
    add(count);
    count *= Math.min(2, Math.max(0.5, SLICE_MS / (performance.now() - started || 1)));
    if (content.rest) setTimeout(step);
    else finish();
  };
  requestAnimationFrame(() => setTimeout(step)); // 前几页先画出来
}
