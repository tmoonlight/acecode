// 把选中的幻灯片内容放进对话输入框,作为引用卡片。
import { DESKTOP_CONTEXT_ACTION_EVENT, DESKTOP_CONTEXT_ACTIONS } from '../desktopContextMenu.js';
import { createSelectionAnnotation, createSelectionContext, selectionAnnotationGroupKey } from '../selectionChatContext.js';
import { shapeRect } from './geometry.js';
import { storyText } from './text.js';

// 给模型看的说明:第几页、每个对象在文件里的编号(p:cNvPr 的 id)、位置和文字。对话里的改稿工具按这个编号找对象。
export function describeSlideSelection(slideIndex, shapes, sourceOf = (shape) => shape.sourceId) {
  const lines = shapes.map((shape) => {
    const rect = shapeRect(shape);
    const place = [rect.x, rect.y, rect.w, rect.h].map(Math.round).join(', ');
    const texts = [];
    const collect = (item) => {
      item.textStories.forEach((story) => { const text = storyText(story).trim(); if (text) texts.push(text); });
      item.children.forEach(collect);
    };
    collect(shape);
    return `- shape id ${sourceOf(shape)} "${shape.name}" (${shape.kind}) at [${place}] px${texts.length ? `:\n${texts.join('\n')}` : ''}`;
  });
  return [`Slide ${slideIndex + 1}`, ...lines].join('\n');
}

// note 是对这处内容写的批注,可以为空。
export function pinSlideSelection(store, path, note = '', target = window) {
  const shapes = store.selectedShapes;
  if (!shapes.length) return false;
  const annotation = createSelectionAnnotation({ text: note });
  const selectionContext = createSelectionContext({
    text: describeSlideSelection(store.slideIndex, shapes, (shape) => store.sourceOf(shape.id)),
    path, kind: 'presentation', place: `slide ${store.slideIndex + 1}`, annotations: annotation ? [annotation] : [],
  });
  const detail = { action: DESKTOP_CONTEXT_ACTIONS.ADD_SELECTION_CONTEXT, target: null, handled: false, selectionContext };
  target.dispatchEvent(new CustomEvent(DESKTOP_CONTEXT_ACTION_EVENT, { detail }));
  if (detail.handled) store.pin(selectionAnnotationGroupKey(selectionContext));
  return detail.handled;
}
