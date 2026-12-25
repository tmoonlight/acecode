// 引擎没有接口、交给后台做的修改(docs/slides.md 的「两条修改的路」),以及用到它们的复制粘贴。
// 指令与对话里的 pptx_edit 相同:页码从 1 数,对象写页面上的 id,发出去之前由 applyEdits 换成文件里的编号。
import { allShapes } from './versions.js';

const page = (store) => store.slideIndex + 1;

export const isTable = (shape) => shape?.graphic?.type === 'table';
export const isChart = (shape) => shape?.graphic?.type === 'chart';
export const canRotate = (shape) => shape.kind === 'shape' || shape.kind === 'picture' || shape.kind === 'group' || shape.kind === 'connector';

// ---- 旋转、翻转、裁剪 ----

export function rotate(store, rotation) {
  const [shape] = store.selectedShapes;
  return store.applyEdits([{ action: 'set_position', slide: page(store), shape: shape.id, rotation: Math.round(rotation * 10) / 10 }]);
}

export function flip(store, axis) {
  const key = axis === 'x' ? 'flip_horizontal' : 'flip_vertical';
  const now = axis === 'x' ? 'flipH' : 'flipV';
  return store.applyEdits(store.selectedShapes.filter(canRotate)
    .map((shape) => ({ action: 'set_position', slide: page(store), shape: shape.id, [key]: !shape[now] })));
}

// crop 的四边是切掉的比例,0 到 1。
export function crop(store, shape, { left, top, right, bottom }) {
  const percent = (value) => Math.round(value * 10000) / 100;
  return store.applyEdits([{
    action: 'crop_picture', slide: page(store), shape: shape.id,
    crop_left: percent(left), crop_top: percent(top), crop_right: percent(right), crop_bottom: percent(bottom),
  }]);
}

export function replacePicture(store, dataUrl) {
  const [shape] = store.selectedShapes;
  return store.applyEdits([{ action: 'add_picture', slide: page(store), shape: shape.id, image: dataUrl }]);
}

// ---- 组合 ----

export const canGroup = (shapes) => shapes.length > 1 && shapes.every((shape) => !shape.placeholder && !isTable(shape));
export const canUngroup = (shapes) => shapes.length === 1 && shapes[0].kind === 'group';

export function group(store) {
  return store.applyEdits([{ action: 'group', slide: page(store), shapes: [...store.selection] }]);
}

export function ungroup(store) {
  return store.applyEdits([{ action: 'ungroup', slide: page(store), shape: store.selection[0] }]);
}

// ---- 复制粘贴 ----

const CLIPBOARD_PREFIX = 'acecode-slides:';
// 形状 { kind: 'shapes', key, bytes, slide, part, shapes, pastes } 或整页 { kind: 'slides', key, bytes, slides },都带 token。
let clipboard = null;

export const heldClipboard = () => clipboard;
export function putClipboard(item) {
  const token = `${CLIPBOARD_PREFIX}${Date.now().toString(36)}${Math.random().toString(36).slice(2, 8)}`;
  clipboard = { ...item, token };
  return token;
}

export const deckKey = (store) => `${store.cwd}\n${store.path}`;

// 记下复制那一刻的整份内容:之后剪掉了、改过了、换到另一份 PPT 里,都照样贴得出来。
// 返回放进系统剪贴板的文字,只是个记号,贴的时候认得出是刚才复制的形状。
export function copySelection(store) {
  if (!store.selection.length) return '';
  return putClipboard({
    kind: 'shapes',
    key: deckKey(store),
    bytes: store.deck.handle.save(),
    slide: store.slideIndex + 1,
    part: store.inFile().slides[store.slideIndex].sourcePartPath,
    shapes: store.selection.map((id) => store.sourceOf(id)),
    pastes: 0,
  });
}

export const canPaste = (text) => !!clipboard && text === clipboard.token;
export const isSlideClipboard = (text) => String(text).startsWith(CLIPBOARD_PREFIX);
// 剪切之后第一次贴在原来的位置。
export function cutSelection(store) {
  const token = copySelection(store);
  if (token) {
    clipboard.pastes = -1;
    store.removeSelection();
  }
  return token;
}

export async function paste(store) {
  const item = clipboard;
  const here = store.inFile().slides[store.slideIndex].sourcePartPath;
  // 贴回原来那页就错开一点,连着贴每次再错开。
  const at = 20 * Math.max(0, item.pastes + (item.key === deckKey(store) && item.part === here ? 1 : 0));
  const done = await store.remotely(() => store.api.pasteSlides(store.cwd, store.path, store.revision, item.bytes,
    { from: item.slide, shapes: item.shapes.join(), to: store.slideIndex + 1, at }));
  if (done) item.pastes += 1;
  return done;
}

export function duplicate(store) {
  return store.applyEdits([{ action: 'copy_shape', slide: page(store), shapes: [...store.selection] }]);
}

// ---- 表格 ----

export function insertTable(store, rows, columns) {
  const size = store.pageRect();
  const width = Math.min(size.w * 0.8, columns * 220);
  const rect = store.insertionRect(width, rows * 40);
  return store.applyEdits([{
    action: 'add_table', slide: page(store), x: rect.x, y: rect.y, width,
    rows: Array.from({ length: rows }, () => Array(columns).fill('')),
  }]);
}

// 光标所在的格子;只是选中表格时是最后一格。
export function currentCell(store) {
  const [shape] = store.selectedShapes;
  if (!isTable(shape)) return null;
  const { rows, grid } = shape.graphic;
  const at = /:table:(\d+):(\d+)/.exec(store.editing?.storyId ?? '');
  return { row: at ? Number(at[1]) : rows.length - 1, column: at ? Number(at[2]) : grid.length - 1 };
}

const TABLE_METHODS = Object.freeze({
  rowAbove: ['insertTableRow', 'row', 'before'], rowBelow: ['insertTableRow', 'row', 'after'],
  columnLeft: ['insertTableColumn', 'column', 'before'], columnRight: ['insertTableColumn', 'column', 'after'],
  deleteRow: ['deleteTableRow', 'row'], deleteColumn: ['deleteTableColumn', 'column'],
});

export function editTable(store, kind) {
  const cell = currentCell(store);
  if (!cell) return;
  const [method, axis, position] = TABLE_METHODS[kind];
  const [shape] = store.selectedShapes;
  store.finishTextEdit(); // 行列变了,光标所在的格子编号跟着变
  store.change((h) => h[method](store.slide.id, shape.id, cell[axis], ...(position ? [position] : [])));
}

// ---- 图表 ----

const SAMPLE = Object.freeze({
  categories: ['类别 1', '类别 2', '类别 3', '类别 4'],
  series: [{ name: '系列 1', values: [4.3, 2.5, 3.5, 4.5] }, { name: '系列 2', values: [2.4, 4.4, 1.8, 2.8] }],
});

export function insertChart(store, kind) {
  const rect = store.insertionRect(760, 440);
  const single = kind === 'pie' || kind === 'doughnut';
  return store.applyEdits([{
    action: 'add_chart', slide: page(store), chart: kind, x: rect.x, y: rect.y, width: rect.w, height: rect.h,
    categories: [...SAMPLE.categories], series: SAMPLE.series.slice(0, single ? 1 : 2).map((item) => ({ ...item })),
  }]);
}

export async function readChart(store, shape) {
  await store.save(); // 后台读的是文件
  return store.api.slidesChart(store.cwd, store.path, shape.graphic.partPath);
}

export function setChartData(store, shape, data) {
  return store.applyEdits([{ action: 'set_chart_data', slide: page(store), shape: shape.id, ...data }]);
}

// ---- 整体外观 ----

// 选中了几页就改几页。
const eachPicked = (store, edit) => store.applyEdits(store.pickedSlides.map((index) => ({ ...edit, slide: index + 1 })));

// 引擎按关系表的顺序给,是乱的;按部件名里的数字排,与 PowerPoint 菜单里的顺序一致。
export const layoutsOf = (store) => [...store.deck.handle.layouts()].sort((a, b) => a.id.localeCompare(b.id, 'en', { numeric: true }));
export const setTheme = (store, theme) => store.applyEdits([{ action: 'set_theme', theme }]);
export const setLayout = (store, name) => eachPicked(store, { action: 'set_layout', layout: name });
export const setBackground = (store, color) => eachPicked(store, { action: 'set_background', fill: color ?? 'none' });

// ---- 组合里的单个对象 ----

// 选中的是组合里的成员:引擎改不了,位置、样式、删除都走后台。
export const selectedMember = (store) => {
  if (store.selection.length !== 1 || store.slide.shapes.some((shape) => shape.id === store.selection[0])) return null;
  return allShapes(store.slide).find((shape) => shape.id === store.selection[0]) ?? null;
};

export function editMember(store, edit) {
  const member = selectedMember(store);
  return member ? store.applyEdits([{ slide: page(store), shape: member.id, ...edit }]) : false;
}
