// 「让 AI 改」:把当前页写成简短的 JSON 给模型,再把模型回的指令换成引擎的修改。
// 模型看到的是 s1(第 1 个对象)、s1.t1(它的第 1 段文字)这样的编号和像素坐标;
// 指令格式的说明在 daemon 那边(slide_edit_suggestion.cpp),两处要一起改。
import { shapeRect, toEmuRect } from './geometry.js';
import { textBoxesOf } from './frame.js';

const shapeRef = (index) => `s${index + 1}`;

export function describeSlideForAi(slide, frame) {
  const boxes = textBoxesOf(frame);
  const shapes = slide.shapes.map((shape, index) => {
    const rect = shapeRect(shape);
    const item = {
      ref: shapeRef(index),
      kind: shape.kind,
      name: shape.name,
      x: Math.round(rect.x),
      y: Math.round(rect.y),
      w: Math.round(rect.w),
      h: Math.round(rect.h),
    };
    if (rect.rot) item.rotation = rect.rot;
    if (shape.resolvedFillColor) item.fill = shape.resolvedFillColor;
    if (shape.placeholder) item.placeholder = shape.placeholder.type ?? true;
    const text = shape.textStories.map((story, i) => {
      const box = boxes.find((candidate) => candidate.storyId === story.id);
      const run = box?.paragraphs[0]?.runs[0];
      return {
        story: `${shapeRef(index)}.t${i + 1}`,
        paragraphs: story.paragraphs.map((p) => p.runs.map((r) => r.text).join('')),
        ...(run && { size: run.fontSizePt, color: run.color }),
        ...(box?.overflow && { overflow: true }),
      };
    }).filter((item2) => shape.textBox || item2.paragraphs.some(Boolean));
    if (text.length) item.text = text;
    return item;
  });
  return { width: Math.round(frame.width), height: Math.round(frame.height), shapes };
}

export function selectedRefs(slide, shapeIds) {
  return shapeIds.map((id) => slide.shapes.findIndex((shape) => shape.id === id))
    .filter((index) => index >= 0).map(shapeRef);
}

const hexColor = (value) => (/^#[0-9a-f]{6}$/i.test(value ?? '') ? value.toUpperCase() : undefined);
const positive = (value) => (Number.isFinite(value) && value > 0 ? value : undefined);
const ALIGNMENTS = new Set(['l', 'ctr', 'r', 'just']);
const KEPT_STYLES = new Set(['bold', 'italic', 'fontSizePt', 'color', 'fontFamily', 'underline']);

// 段落数不变时,每段只换真正改动的那一截,段内其余文字的格式不动;段落数变了才整体重写。
export function textReplacementEdits(story, next) {
  const before = story.paragraphs.map((p) => p.runs.map((r) => r.text).join(''));
  if (before.length !== next.length) {
    return [{
      type: 'setStoryParagraphs',
      storyId: story.id,
      paragraphs: next.map((text, i) => {
        const like = story.paragraphs[Math.min(i, before.length - 1)];
        const style = Object.fromEntries(Object.entries(like.runs[0]?.style ?? {})
          .filter(([key, value]) => value != null && KEPT_STYLES.has(key)));
        return { alignment: like.alignment, runs: [{ text, style }] };
      }),
    }];
  }
  const edits = [];
  let end = before.reduce((sum, text) => sum + text.length, 0) + before.length - 1;
  for (let i = before.length - 1; i >= 0; i -= 1) { // 从后往前,前面的位置不会被后面的修改带偏
    const start = end - before[i].length;
    const a = before[i];
    const b = next[i];
    if (a !== b) {
      let head = 0;
      while (head < a.length && head < b.length && a[head] === b[head]) head += 1;
      let tail = 0;
      while (tail < a.length - head && tail < b.length - head
        && a[a.length - 1 - tail] === b[b.length - 1 - tail]) tail += 1;
      edits.push({
        type: 'replaceText',
        storyId: story.id,
        start: start + head,
        end: start + a.length - tail,
        text: b.slice(head, b.length - tail),
      });
    }
    end = start - 1;
  }
  return edits;
}

const OPERATION_NAMES = Object.freeze({
  text: '改文字', format: '改样式', align: '对齐', rect: '移动', fill: '改填充', stroke: '改边框', remove: '删除',
  add_text: '加文字', add_shape: '加形状',
});

// 模型的回复 → { note, edits, items }。items 是一条条修改({ name, about, edits }),给用户逐条取舍;edits 是它们连起来。
// 认不出的指令、指向不存在对象的指令一律丢掉;整段不是 JSON 才算失败。
export function parseAiEdit(reply, slide) {
  let data;
  try {
    data = JSON.parse(String(reply).match(/\{[\s\S]*\}/)[0]);
  } catch {
    return null;
  }
  const shapeFor = (ref) => slide.shapes[Number(/^s(\d+)/.exec(ref ?? '')?.[1]) - 1];
  const storyFor = (ref) => shapeFor(ref)?.textStories[Number(/\.t(\d+)$/.exec(ref ?? '')?.[1]) - 1];
  const slideId = slide.id;
  const items = [];
  for (const item of Array.isArray(data.edits) ? data.edits : []) {
    if (!item || typeof item !== 'object') continue;
    const edits = [];
    const shape = shapeFor(item.shape);
    const story = storyFor(item.story);
    const rect = [item.x, item.y, item.w, item.h].every(Number.isFinite) && item.w > 0 && item.h >= 0
      ? toEmuRect(item) : null;
    const style = {
      ...(typeof item.bold === 'boolean' && { bold: item.bold }),
      ...(typeof item.italic === 'boolean' && { italic: item.italic }),
      ...(positive(item.size) && { fontSizePt: item.size }),
      ...(hexColor(item.color) && { color: hexColor(item.color) }),
    };
    const textEnd = story ? story.length - 1 : 0; // 引擎的长度多算了最后一个段落标记
    if (item.op === 'text' && story && Array.isArray(item.paragraphs) && item.paragraphs.length) {
      edits.push(...textReplacementEdits(story, item.paragraphs.map((text) => String(text).replace(/\s*[\r\n]+\s*/g, ' '))));
    } else if (item.op === 'format' && story && Object.keys(style).length) {
      const text = story.paragraphs.map((p) => p.runs.map((r) => r.text).join('')).join('\n');
      const start = item.find ? text.indexOf(item.find) : 0;
      const end = item.find ? start + String(item.find).length : textEnd;
      if (start >= 0 && end > start) edits.push({ type: 'formatText', storyId: story.id, start, end, patch: style });
    } else if (item.op === 'align' && story && ALIGNMENTS.has(item.value)) {
      edits.push({ type: 'setParagraphAlignment', storyId: story.id, start: 0, end: textEnd, alignment: item.value });
    } else if (item.op === 'rect' && shape && rect) {
      edits.push({ type: 'setShapeRect', slideId, shapeId: shape.id, rect });
    } else if (item.op === 'fill' && shape) {
      edits.push({ type: 'setShapeFill', slideId, shapeId: shape.id, color: hexColor(item.color) ?? null });
    } else if (item.op === 'stroke' && shape) {
      const stroke = {
        ...(hexColor(item.color) && { color: hexColor(item.color) }),
        ...(positive(item.width) && { widthPt: item.width }),
      };
      if (Object.keys(stroke).length) edits.push({ type: 'setShapeStroke', slideId, shapeId: shape.id, stroke });
    } else if (item.op === 'remove' && shape) {
      edits.push({ type: 'removeShape', slideId, shapeId: shape.id });
    } else if (item.op === 'add_text' && rect && item.text) {
      edits.push({ type: 'addTextBox', slideId, draft: { name: 'Text Box', rect, text: String(item.text), style } });
    } else if (item.op === 'add_shape' && rect && /^[a-zA-Z0-9]{2,30}$/.test(item.geometry ?? '')) {
      edits.push({
        type: 'addShape',
        slideId,
        draft: { name: 'Shape', geometry: item.geometry, rect, fill: hexColor(item.fill) ?? null },
      });
    }
    if (!edits.length) continue;
    const about = String(item.paragraphs?.join(' ') ?? item.text ?? (shapeFor(item.story) ?? shape)?.name ?? '').trim();
    items.push({ name: OPERATION_NAMES[item.op], about: about.length > 24 ? `${about.slice(0, 24)}…` : about, edits });
  }
  return { note: typeof data.note === 'string' ? data.note.trim().slice(0, 200) : '', edits: items.flatMap((item) => item.edits), items };
}
