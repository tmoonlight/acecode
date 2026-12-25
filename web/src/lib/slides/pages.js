// 缩略图栏里的整页操作:多选、插入点、复制粘贴(可以跨文件)、复制一份、移动、删除、隐藏。规矩照 PowerPoint。
// 选中的页按 id 记在 store.pickedIds,当前页总算选中;换到别的页(goTo)就只剩那一页。
// 插入点(store.insertAt)放在两页之间时没有选中的页:作用于选中页的操作都不做,新建和粘贴放在那里。
import { deckKey, heldClipboard, putClipboard } from './actions.js';

const idsOf = (store) => store.snapshot.slides.map((slide) => slide.id);

function show(store, index, ids, anchor) {
  store.finishTextEdit();
  store.selection = [];
  store.slideIndex = index;
  store.pickedIds = ids;
  store.pickAnchor = anchor;
  store.insertAt = null;
  store.error = '';
  store.emit();
}

// toggle:Ctrl 点,加上或去掉这一页。extend:Shift 点,从起点选到这一页。
export function pickSlide(store, index, { toggle = false, extend = false } = {}) {
  const ids = idsOf(store);
  if (index < 0 || index >= ids.length) return;
  const picked = store.pickedSlides;
  if (extend) {
    const start = ids.indexOf(store.pickAnchor);
    const anchor = start < 0 ? store.slideIndex : start; // 起点那页可能已经被撤销掉
    show(store, index, ids.slice(Math.min(anchor, index), Math.max(anchor, index) + 1), ids[anchor]);
  } else if (toggle && picked.includes(index)) {
    const rest = picked.filter((item) => item !== index);
    if (!rest.length) return; // 至少留着一页选中
    const next = index === store.slideIndex ? rest.reduce((a, b) => (Math.abs(b - index) < Math.abs(a - index) ? b : a)) : store.slideIndex;
    show(store, next, rest.map((item) => ids[item]), ids[next]);
  } else {
    show(store, index, toggle ? [...picked, index].map((item) => ids[item]) : [], ids[index]);
  }
}

export function pickAllSlides(store) {
  show(store, store.slideIndex, idsOf(store), store.slide.id);
}

// 把插入点放进第 gap 条缝。画布上仍是原来那一页。
export function placeInsertion(store, gap) {
  show(store, store.slideIndex, [], null);
  store.insertAt = gap;
  store.emit();
}

const nonePicked = (store) => store.insertAt !== null;

// 把 picked 这几页(按先后)作为一块放到第 gap 条缝里,要依次做哪几次「把 id 移成第 to 页」。
// 往后移的从后往前做,往前移的从前往后做,每一次落下去就是最后的位置。
export function moveSteps(ids, picked, gap) {
  const moving = new Set(picked);
  const start = ids.slice(0, gap).filter((id) => !moving.has(id)).length;
  const steps = ids.filter((id) => moving.has(id)).map((id, i) => ({ id, from: ids.indexOf(id), to: start + i }));
  return [...steps.filter(({ from, to }) => from < to).reverse(), ...steps.filter(({ from, to }) => from > to)];
}

export function moveSlides(store, gap) {
  const ids = idsOf(store);
  const steps = moveSteps(ids, store.pickedSlides.map((index) => ids[index]), gap);
  return steps.length > 0 && store.change((h) => steps.forEach(({ id, to }) => h.moveSlide(id, to)), { allSlides: true });
}

// 往前 / 往后挪一页,toEnd 时挪到最前 / 最后。
export function shiftSlides(store, direction, toEnd = false) {
  if (nonePicked(store)) return false;
  const picked = store.pickedSlides;
  const count = store.snapshot.slides.length;
  if (direction < 0) return moveSlides(store, toEnd ? 0 : Math.max(0, picked[0] - 1));
  return moveSlides(store, toEnd ? count : Math.min(count, picked.at(-1) + 2));
}

// 新出来的这一段选中,停在第一页。
function pickRange(store, from, count) {
  const ids = idsOf(store).slice(from, from + count);
  if (ids.length) show(store, from, ids, ids[0]);
}

// 副本排在一起,默认放在选中的最后一页后面。
export function duplicateSlides(store, gap = store.pickedSlides.at(-1) + 1) {
  if (nonePicked(store)) return false;
  const ids = idsOf(store);
  const picked = store.pickedSlides.map((index) => ids[index]);
  store.finishTextEdit();
  if (!store.change((h) => picked.forEach((id, i) => h.duplicateSlide(id, gap + i)), { allSlides: true })) return false;
  pickRange(store, gap, picked.length);
  return true;
}

const keepsOne = (store) => {
  if (store.pickedSlides.length < store.snapshot.slides.length) return true;
  store.error = '至少要留一页';
  store.emit();
  return false;
};

export function deleteSlides(store) {
  if (nonePicked(store) || !keepsOne(store)) return false;
  const ids = idsOf(store);
  const picked = store.pickedSlides;
  store.finishTextEdit();
  if (!store.change((h) => picked.forEach((index) => h.deleteSlide(ids[index])), { allSlides: true })) return false;
  pickSlide(store, Math.min(picked[0], store.snapshot.slides.length - 1));
  return true;
}

// 都已经隐藏了就恢复,否则全部隐藏。引擎没有这个接口,由后台改。
export const allHidden = (store) => store.pickedSlides.every((index) => store.hiddenSlides.has(store.snapshot.slides[index].id));
export function toggleHidden(store) {
  if (nonePicked(store)) return false;
  const hidden = !allHidden(store);
  return store.applyEdits(store.pickedSlides.map((index) => ({ action: 'set_hidden', slide: index + 1, hidden })));
}

// ---- 剪贴板 ----

// 与复制形状相同:留下复制那一刻的整份内容,返回放进系统剪贴板的记号。只读的 PPT 也能复制。
export function copySlides(store) {
  if (nonePicked(store)) return '';
  return putClipboard({ kind: 'slides', key: deckKey(store), bytes: store.deck.handle.save(), slides: store.pickedSlides.map((index) => index + 1) });
}

export function cutSlides(store) {
  if (store.busy || nonePicked(store) || !keepsOne(store)) return '';
  const token = copySlides(store);
  return deleteSlides(store) ? token : '';
}

export const slidesHeld = () => heldClipboard()?.kind === 'slides';
// 从另一份 PPT 复制来的才有「用谁的主题」这个选择。
export const heldFromElsewhere = (store) => heldClipboard()?.key !== deckKey(store);

// 贴在插入点,没有放插入点时是选中的最后一页后面。keepDesign:连原来的母版和主题一起带来;否则用这一份的主题。
export async function pasteSlides(store, { keepDesign = false } = {}) {
  const item = heldClipboard();
  if (item?.kind !== 'slides') return false;
  const at = store.insertionPoint;
  const done = await store.remotely(() => store.api.pasteSlides(store.cwd, store.path, store.revision, item.bytes, {
    slides: item.slides.join(), to: at, ...(keepDesign && { design: 'keep' }), ...(!heldFromElsewhere(store) && { same: 1 }),
  }));
  if (done) pickRange(store, at, item.slides.length);
  return done;
}
