// 表格控件(x-data-spreadsheet)的一层包装。控件只用来显示和选取;它多年不更新,有几处要在外面补:
//
// - 在 window 上挂的按键、粘贴监听从不解绑,旧预览会一直抢方向键和 Ctrl+C,所以创建时记下来,销毁时摘掉。
// - 切换工作表时滚动条停在上一张表的位置。
// - 以 = 开头的文字会被它自己的算式引擎算一遍,认得的函数很少,算出来的不可信,一律关掉。
// - 每次选中都会把焦点抢到它自己那个看不见的输入框里。能编辑时焦点要在我们的输入框里,不让它抢。
// - 标签上双击改名、右键删除、加号新建都只改它自己那份,文件不变,预览里不放出来。
import { officePreviewLogicalSize } from '../officePreviewZoom.js';

const MIN_VIEW = 120;

const loadControl = async () => {
  await Promise.all([import('x-data-spreadsheet/dist/xspreadsheet.css'), import('x-data-spreadsheet/dist/xspreadsheet.js')]);
  if (typeof window.x_spreadsheet !== 'function') throw new Error('x-spreadsheet renderer unavailable');
  return window.x_spreadsheet;
};

function recordWindowListeners(create) {
  const added = [];
  const original = window.addEventListener;
  window.addEventListener = function addEventListener(...args) {
    added.push(args);
    return original.apply(this, args);
  };
  try {
    return [create(), () => added.forEach(([type, listener, options]) => window.removeEventListener(type, listener, options))];
  } finally {
    window.addEventListener = original;
  }
}

// 控件会改动交给它的行列对象。
const controlSheet = ({ name, rows, cols, merges, styles }) => ({ name, rows: { ...rows }, cols: { ...cols }, merges, styles });
const range = ({ sri, sci, eri, eci }) => ({ sri, sci, eri, eci });

// options.zoom() 给当前缩放;options.onChange() 在选区、工作表、滚动或大小变化后调用。
export async function createSheetGrid(host, { tabs, zoom, onChange = () => {}, cancelled = () => false }) {
  const factory = await loadControl();
  if (cancelled()) return null;
  const [control, removeListeners] = recordWindowListeners(() => factory(host, {
    mode: 'read',
    evalPaused: true,
    showToolbar: false,
    showGrid: true,
    showContextmenu: false,
    showBottomBar: tabs,
    view: {
      height: () => officePreviewLogicalSize(host.clientHeight, zoom(), MIN_VIEW),
      width: () => officePreviewLogicalSize(host.clientWidth, zoom(), MIN_VIEW),
    },
    row: { len: 100, height: 24 },
    col: { len: 26, width: 100, indexWidth: 46, minWidth: 60 },
  }));
  const { sheet, bottombar } = control;

  // 控件按「刚好越过」算滚动位置,给它边界值会多滚一行,所以少给 1。
  const beforeEdge = (value) => Math.max(0, value - 1);
  const alignScrollbars = () => {
    sheet.verticalScrollbar.move({ top: beforeEdge(sheet.data.scroll.y) });
    sheet.horizontalScrollbar.move({ left: beforeEdge(sheet.data.scroll.x) });
  };
  const restore = (data, saved) => {
    if (!saved) return;
    const Range = data.selector.range.constructor;
    const clamp = (value, len) => Math.min(value, len - 1);
    const { sri, sci, eri, eci } = saved.range;
    data.selector.range = new Range(clamp(sri, data.rows.len), clamp(sci, data.cols.len), clamp(eri, data.rows.len), clamp(eci, data.cols.len));
    data.selector.setIndexes(clamp(saved.row, data.rows.len), clamp(saved.column, data.cols.len));
    const { width, height } = sheet.getTableOffset();
    data.scrollx(beforeEdge(Math.min(saved.x, Math.max(0, data.cols.totalWidth() - width))), () => {});
    data.scrolly(beforeEdge(Math.min(saved.y, Math.max(0, data.rows.totalHeight() - height))), () => {});
  };

  for (const scrollbar of [sheet.verticalScrollbar, sheet.horizontalScrollbar]) {
    const { moveFn } = scrollbar;
    scrollbar.moveFn = (...args) => { moveFn(...args); onChange(); };
  }
  if (bottombar) {
    const { swapFunc } = bottombar;
    bottombar.swapFunc = (index) => {
      swapFunc(index);
      alignScrollbars();
      onChange();
    };
    const block = (event) => { if (event.target.closest?.('.x-spreadsheet-bottombar')) event.stopPropagation(); };
    host.addEventListener('dblclick', block, true);
    host.addEventListener('contextmenu', block, true);
  }
  sheet.on('cell-selected', () => onChange());
  sheet.on('cells-selected', () => onChange());

  const grid = {
    get index() { return control.datas.indexOf(sheet.data); },
    get selection() { return range(sheet.data.selector.range); },
    // 要改的一块:点表头选中的是整列、整行,不只是眼前这些格子。
    get area() {
      const { rows, cols } = sheet.data;
      const area = grid.selection;
      return { ...area, wholeColumns: area.sri === 0 && area.eri >= rows.len - 1, wholeRows: area.sci === 0 && area.eci >= cols.len - 1 };
    },
    // 只点了一格(合并的格子也算一格)。
    get single() {
      const { range: selected, ri, ci } = sheet.data.selector;
      const merged = sheet.data.merges.getFirstIncludes(ri, ci);
      return merged ? merged.within(selected) && selected.within(merged) : !selected.multiple();
    },
    // 每张表看到哪、选中什么,按工作表名记。换内容、切走再回来时用。
    view() {
      return {
        active: sheet.data.name,
        sheets: Object.fromEntries(control.datas.map((data) => [data.name, {
          x: data.scroll.x, y: data.scroll.y, range: range(data.selector.range), row: data.selector.ri, column: data.selector.ci,
        }])),
      };
    },
    load(sheets, view) {
      control.loadData(sheets.map(controlSheet));
      grid.resize();
      if (!view) return;
      control.datas.forEach((data) => restore(data, Object.hasOwn(view.sheets, data.name) ? view.sheets[data.name] : null));
      const active = Math.max(0, control.datas.findIndex((data) => data.name === view.active));
      if (bottombar) bottombar.clickSwap2(bottombar.items[active]);
      else sheet.resetData(control.datas[active]);
      grid.resize();
    },
    // 内容就地改过:换上改过的行,选区和滚动位置不动。
    refresh(sheets) {
      control.datas.forEach((data, at) => {
        const { rows, cols, styles } = controlSheet(sheets[at]);
        data.setData({ rows, cols, styles });
      });
      grid.resize();
    },
    keepFocus(kept) {
      const { hideInput } = sheet.selector.br;
      if (kept) hideInput.focus = () => hideInput;
      else delete hideInput.focus;
    },
    resize() {
      const root = host.querySelector(':scope > .x-spreadsheet');
      if (root) root.style.zoom = String(zoom());
      sheet.reload();
      sheet.selector.resetAreaOffset();
      alignScrollbars();
      onChange();
    },
    // 一块区域在 host 里的位置,只算露出来的部分;完全滚出去时为 null。
    rectOf(area) {
      const { left, top, width, height } = sheet.data.getRect(area);
      const table = sheet.getTableOffset();
      const x = Math.max(0, left);
      const y = Math.max(0, top);
      const right = Math.min(table.width, left + width);
      const bottom = Math.min(table.height, top + height);
      if (right <= x || bottom <= y) return null;
      const scale = zoom();
      return { left: (table.left + x) * scale, top: (table.top + y) * scale, width: (right - x) * scale, height: (bottom - y) * scale };
    },
    // 一格在 host 里的位置,合并的格子算整块。
    cellRect(row, column) {
      return grid.rectOf(sheet.data.merges.getFirstIncludes(row, column) ?? { sri: row, sci: column, eri: row, eci: column });
    },
    // 切到某张表并选中一格,看不见时滚过去。
    goTo(index, row, column) {
      if (control.datas[index] !== sheet.data && bottombar) bottombar.clickSwap2(bottombar.items[index]);
      const { data } = sheet;
      if (row >= data.rows.len || column >= data.cols.len) return;
      sheet.selector.set(row, column);
      const { left, top, width, height } = data.getRect({ sri: row, sci: column, eri: row, eci: column });
      const table = sheet.getTableOffset();
      if (left < 0 || left + width > table.width) data.scrollx(beforeEdge(Math.max(0, data.cols.sumWidth(0, column) - table.width / 3)), () => {});
      if (top < 0 || top + height > table.height) data.scrolly(beforeEdge(Math.max(0, data.rows.sumHeight(0, row) - table.height / 3)), () => {});
      grid.resize();
    },
    // 当前格子。合并的格子是左上角那一格。
    get cell() {
      const { ri, ci } = sheet.data.selector;
      const merged = sheet.data.merges.getFirstIncludes(ri, ci);
      return merged ? { row: merged.sri, column: merged.sci } : { row: Math.max(0, ri), column: Math.max(0, ci) };
    },
    // 往下或往右走一格:合并的格子算一格,跳过隐藏的行列。
    step(down, across) {
      const { rows, cols } = sheet.data;
      const { row, column } = grid.cell;
      const { eri = row, eci = column } = sheet.data.merges.getFirstIncludes(row, column) ?? {};
      const next = (from, by, len, hidden) => {
        let at = from + by;
        while (by && at > 0 && at < len - 1 && hidden(at)) at += by;
        return Math.min(len - 1, Math.max(0, at));
      };
      grid.goTo(grid.index, next(down > 0 ? eri : row, down, rows.len, (at) => rows.isHide(at)), next(across > 0 ? eci : column, across, cols.len, (at) => cols.isHide(at)));
    },
    // 屏幕上这一点是哪一格,在表头上或外面时行列是负数。
    cellAtPoint(clientX, clientY) {
      const box = host.getBoundingClientRect();
      const scale = zoom();
      return sheet.data.getCellRectByXY((clientX - box.left) / scale, (clientY - box.top) / scale);
    },
    // 屏幕上这一点是不是已经选中的单元格:右键点在选区外面时先改选那一格。
    selectAt(clientX, clientY) {
      const { ri, ci } = grid.cellAtPoint(clientX, clientY);
      const { sri, sci, eri, eci } = sheet.data.selector.range;
      if (ri < 0 || ci < 0 || (ri >= sri && ri <= eri && ci >= sci && ci <= eci)) return;
      sheet.selector.set(ri, ci);
      sheet.table.render();
      onChange();
    },
    dispose() {
      removeListeners();
      host.replaceChildren();
    },
  };
  return grid;
}
