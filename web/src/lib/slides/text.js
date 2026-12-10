// 幻灯片里改字的纯逻辑:光标移动、选区、跨段删除。
// 位置是整段文字里的 UTF-16 下标,段与段之间算一个换行符。

export function storyText(story) {
  return story ? story.paragraphs.map((p) => p.runs.map((r) => r.text).join('')).join('\n') : '';
}

export function stepCharacter(text, position, direction) {
  if (direction < 0) {
    const code = text.charCodeAt(position - 1);
    return Math.max(0, position - (code >= 0xdc00 && code <= 0xdfff ? 2 : 1));
  }
  const code = text.charCodeAt(position);
  return Math.min(text.length, position + (code >= 0xd800 && code <= 0xdbff ? 2 : 1));
}

let segmenter;
function words(text) {
  if (segmenter === undefined) {
    segmenter = typeof Intl !== 'undefined' && Intl.Segmenter ? new Intl.Segmenter('zh', { granularity: 'word' }) : null;
  }
  if (segmenter) return Array.from(segmenter.segment(text), (s) => ({ index: s.index, text: s.segment }));
  return Array.from(text.matchAll(/\s+|[\w]+|[^\w\s]/g), (m) => ({ index: m.index, text: m[0] }));
}

export function stepWord(text, position, direction) {
  const cuts = words(text)
    .filter((word) => word.text.trim())
    .map((word) => (direction < 0 ? word.index : word.index + word.text.length));
  if (direction < 0) return cuts.filter((cut) => cut < position).pop() ?? 0;
  return cuts.find((cut) => cut > position) ?? text.length;
}

export function wordAt(text, position) {
  const word = words(text).find((item) => position >= item.index && position < item.index + item.text.length);
  return word ? [word.index, word.index + word.text.length] : [position, position];
}

const setStyles = (style) => Object.fromEntries(Object.entries(style || {}).filter(([, value]) => value != null));

function sliceRuns(paragraph, from, to) {
  let at = 0;
  return paragraph.runs.flatMap((run) => {
    const text = run.text.slice(Math.max(0, from - at), Math.max(0, to - at));
    at += run.text.length;
    return text ? [{ text, style: setStyles(run.style) }] : [];
  });
}

// 删除 [from, to)。同一段里直接删;跨段时引擎不支持,改成给出整份段落的新内容,
// 由引擎按内容对齐原段落,没碰到的段格式和缩进不变。
export function planDelete(story, from, to) {
  let at = 0;
  const spans = story.paragraphs.map((paragraph) => {
    const length = paragraph.runs.reduce((sum, run) => sum + run.text.length, 0);
    const span = { start: at, end: at + length };
    at += length + 1;
    return span;
  });
  const first = spans.findIndex((span) => from <= span.end);
  const last = spans.findIndex((span) => to <= span.end);
  if (first < 0 || last < 0 || first === last) return { kind: 'range', from, to };
  const whole = (paragraph) => ({ alignment: paragraph.alignment, runs: sliceRuns(paragraph, 0, Infinity) });
  const joined = {
    alignment: story.paragraphs[first].alignment,
    runs: [
      ...sliceRuns(story.paragraphs[first], 0, from - spans[first].start),
      ...sliceRuns(story.paragraphs[last], to - spans[last].start, Infinity),
    ],
  };
  return {
    kind: 'paragraphs',
    paragraphs: [
      ...story.paragraphs.slice(0, first).map(whole),
      joined,
      ...story.paragraphs.slice(last + 1).map(whole),
    ],
  };
}
