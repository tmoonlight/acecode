import assert from 'node:assert/strict';
import test from 'node:test';
import { sheetRequest, wordRequest } from './documentAi.js';
import { clearCells, commitCell, draggedLines, formatCells, pasteCells, relocateCell, resizeLines } from './sheetEdits.js';
import { buildWorkbook, cellAt, cellInput, parseClipboardTable, patchWorkbook } from './sheetView.js';

const LOOKS = [
  {}, { format: '0.00%' }, { format: 'yyyy/m/d' }, { format: '¥#,##0.00' }, { format: 'yyyy年m月d日 aaaa' }, { format: '@' },
  { bold: true, fill: '#ff0000', size: 14 }, { format: 'h:mm' }, { border: { right: ['thin', '#111111'] } }, { format: '[>1]"多";"少"' },
];
// [行, 列, 格式, 种类, 值, 公式?],行列从 1 数,与 sheet_view.hpp 给的一样。
const workbook = (cells, extra = {}) => buildWorkbook({ styles: LOOKS, date1904: false, sheets: [{ name: 'S', cells, rows: [], columns: [], ...extra }] });
const shown = (content, row, column) => cellAt(content, 'S', row - 1, column - 1)?.text;
const typed = (content, row, column) => cellInput(content, cellAt(content, 'S', row - 1, column - 1));

test('values are written the way Excel shows them', () => {
  const content = workbook([
    [1, 1, 0, 'n', 1234.5], [1, 2, 1, 'n', 0.125], [1, 3, 2, 'n', 46378], [1, 4, 3, 'n', 1234.5], [1, 5, 4, 'n', 46378],
    [2, 1, 0, 's', '00123'], [2, 2, 0, 'b', true], [2, 3, 0, 'e', '#DIV/0!'], [2, 4, 0, '?', null, 'SUM(A1:B1)'], [2, 5, 9, 'n', 3],
  ]);
  assert.deepEqual([1, 2, 3, 4, 5].map((column) => shown(content, 1, column)), ['1234.5', '12.50%', '2026/12/22', '¥1,234.50', '2026年12月22日 星期二']);
  assert.deepEqual([1, 2, 3, 4, 5].map((column) => shown(content, 2, column)), ['00123', 'TRUE', '#DIV/0!', '待重算', '多']);
  assert.equal(cellAt(content, 'S', 1, 3).pending, true);
  // 与 Excel 对过:逢五离开零的方向进,舍入成零不带负号,时间分上午下午。
  const looks = [{ format: '#,##0' }, { format: '#,##0.00' }, { format: '上午/下午h"时"mm"分"' }, { format: '[$-804]aaa' }];
  const exact = buildWorkbook({ styles: looks, date1904: false, sheets: [{ name: 'S', cells: [
    [1, 1, 0, 'n', -1234.5], [1, 2, 0, 'n', -0.25], [1, 3, 1, 'n', 99999.995], [1, 4, 2, 'n', 0.75], [1, 5, 3, 'n', 46378],
  ] }] });
  assert.deepEqual([1, 2, 3, 4, 5].map((column) => shown(exact, 1, column)), ['-1,235', '0', '100,000.00', '下午6时00分', '周二']);
  const style = (row, column) => content.palette.list[cellAt(content, 'S', row, column).style];
  assert.deepEqual([style(0, 0).align, style(1, 0).align, style(1, 1).align], ['right', 'left', 'center']);
});

// 打开一格再原样按回车不能改变它:文字「00123」不能变成数字,日期不能变成 46378。
test('a cell is edited in a form that reads back as the same value', () => {
  const content = workbook([
    [1, 1, 0, 'n', 1234.5], [1, 2, 1, 'n', 0.125], [1, 3, 2, 'n', 46378], [1, 4, 7, 'n', 0.5], [1, 5, 2, 'n', 46378.25],
    [2, 1, 0, 's', '00123'], [2, 2, 5, 's', '00123'], [2, 3, 0, 'b', false], [2, 4, 0, '?', null, 'SUM(A1:B1)'], [2, 5, 0, 's', '普通文字'],
  ]);
  assert.deepEqual([1, 2, 3, 4, 5].map((column) => typed(content, 1, column)), ['1234.5', '12.5%', '2026-12-22', '12:00:00', '2026-12-22 6:00:00']);
  assert.deepEqual([1, 2, 3, 4, 5].map((column) => typed(content, 2, column)), ["'00123", '00123', 'FALSE', '=SUM(A1:B1)', '普通文字']);
  assert.equal(typed(content, 9, 9), '');
});

test('looks, sizes, hidden rows and merged borders reach the grid', () => {
  const content = workbook([[1, 1, 6, 's', '标题'], [1, 2, 8, '', null], [2, 1, 0, 's', '两行\n文字'], [3, 1, 0, 's', '右边是空的所以要放宽到能看见']], {
    merges: ['A1:B1'], rows: [[1, 30, false], [4, null, true]], columns: [[1, 1, 10, false], [3, 3, null, true]],
  });
  const [sheet] = content.sheets;
  const style = content.palette.list[sheet.rows[0].cells[0].style];
  assert.deepEqual([style.bgcolor, style.font.bold, style.border], ['#ff0000', true, { right: ['thin', '#111111'] }], '合并后的右边线来自最右那格');
  assert.deepEqual(sheet.rows[0].cells[0].merge, [0, 1], '控件要靠它才把几格画成一格');
  patchWorkbook(content, { sheets: [{ name: 'S', cells: [[1, 1, 0, '', null]] }] });
  assert.deepEqual([shown(content, 1, 1), sheet.rows[0].cells[0].merge], ['', [0, 1]], '清空后还是合并的');
  assert.deepEqual([sheet.rows[0].height, sheet.rows[1].height, sheet.rows[3].hide, sheet.cols[2].hide], [40, 44, true, true]);
  assert.ok(sheet.cols[0].width > 150);
  assert.deepEqual([sheet.rows.len, sheet.cols.len], [100, 26], '空的地方留着往后填');
});

test('a saved change replaces only the cells it touched', () => {
  const content = workbook([[1, 1, 0, 'n', 1], [1, 2, 0, 'n', 2, 'A1*2'], [90, 30, 0, 's', '远处']]);
  const far = cellAt(content, 'S', 89, 29);
  assert.equal(patchWorkbook(content, { sheets: [{ name: 'S', cells: [[1, 1, 0, 'n', 5], [1, 2, 0, '?', null, 'A1*2'], [2, 1, 0, '', null], [200, 1, 0, 'n', 7]] }] }), true);
  assert.deepEqual([shown(content, 1, 1), shown(content, 1, 2), shown(content, 200, 1), cellAt(content, 'S', 89, 29) === far], ['5', '待重算', '7', true]);
  assert.equal(content.sheets[0].rows.len, 230);
  // 格式表换了以后,同一个编号照新的画。
  assert.equal(patchWorkbook(content, { styles: [{}, { bold: true }], sheets: [{ name: 'S', cells: [[1, 1, 1, 'n', 5]] }] }), true);
  assert.equal(content.palette.list[cellAt(content, 'S', 0, 0).style].font.bold, true);
  assert.equal(patchWorkbook(content, { sheets: [{ name: '没有的表', cells: [] }] }), false);
});

test('typing one cell sends one cell and knows when it changed elsewhere', () => {
  const content = workbook([[2, 2, 0, 'n', 12], [2, 3, 0, 'n', 3]]);
  const op = commitCell(content, { sheet: 'S', row: 1, column: 1, text: '=B9*2' });
  assert.deepEqual(op.edits, [{ action: 'set_cells', sheet: 'S', cell: 'B2', typed: true, values: [['=B9*2']] }]);
  op.show(content);
  assert.equal(shown(content, 2, 2), '待重算');
  assert.equal(op.unchanged(workbook([[2, 2, 0, 'n', 12], [2, 3, 0, 'n', 99]])), true, '旁边的格子变了不算');
  const theirs = workbook([[2, 2, 0, 'n', 500]]);
  assert.deepEqual([op.unchanged(theirs), op.place, op.theirs(theirs)], [false, 'B2', '500']);
  assert.deepEqual(relocateCell(theirs, { sheet: 'S', row: 1, column: 1, text: '12', original: '12' }).text, '500');
  assert.equal(relocateCell(theirs, { sheet: '删掉的表', row: 1, column: 1 }), null);
});

test('clipboard text from Excel becomes rows of cells', () => {
  assert.deepEqual(parseClipboardTable('甲\t1\r\n乙\t2\r\n'), [['甲', '1'], ['乙', '2']]);
  assert.deepEqual(parseClipboardTable('"两行\n文字"\t"带""引号"""\n\t末尾'), [['两行\n文字', '带"引号"'], ['', '末尾']]);
  assert.deepEqual(parseClipboardTable('"没有收尾\t乙'), [['"没有收尾', '乙']]);
  assert.deepEqual(parseClipboardTable('说"你好"'), [['说"你好"']]);
});

test('a pasted block, a cleared range and a format are one change each', () => {
  const content = workbook([[1, 1, 0, 'n', 1], [2, 1, 0, '?', null, 'A1'], [2, 2, 6, '', null]]);
  const area = { sri: 0, sci: 0, eri: 1, eci: 1 };
  assert.deepEqual(pasteCells(content, 'S', area, [['x', ''], ['y', 'z'], ['w', '']]).edits[0], {
    action: 'set_cells', sheet: 'S', cell: 'A1', typed: true, values: [['x', null], ['y', 'z'], ['w', null]],
  });
  assert.deepEqual(pasteCells(content, 'S', area, [['7']]).edits[0].values, [['7', '7'], ['7', '7']], '一格填满选中的几格');
  assert.deepEqual(pasteCells(content, 'S', { ...area, eri: 99, wholeColumns: true }, [['7']]).edits[0].values, [['7']], '整列只贴第一格');
  const cleared = clearCells(content, 'S', { ...area, wholeColumns: true });
  assert.deepEqual(cleared.edits, [{ action: 'clear', sheet: 'S', range: 'A:B' }]);
  cleared.show(content);
  assert.deepEqual([shown(content, 1, 1), cellAt(content, 'S', 1, 1).look], ['', 6], '清空不动格式');
  assert.equal(clearCells(content, 'S', { sri: 5, sci: 5, eri: 9, eci: 9 }), null);
  assert.deepEqual(formatCells('S', { sri: 2, sci: 0, eri: 2, eci: 25, wholeRows: true }, { bold: true }).edits, [{ action: 'format', sheet: 'S', range: '3:3', bold: true }]);
});

test('dragging a border changes that line, or every line of a selected block', () => {
  // 场景:整列选中了 B:D,拖其中一列的边线;再拖没选中的 F 列;再拖一行。
  // 期望:选中的几列一起变,没选中的只变自己,写进文件的宽度换回来还是同样的像素。
  const content = workbook([[1, 1, 0, 'n', 1]]);
  const columns = { sri: 0, eri: 99, sci: 1, eci: 3, wholeColumns: true, wholeRows: false };
  assert.deepEqual(draggedLines(columns, { column: true, at: 2 }), { column: true, first: 1, last: 3 });
  assert.deepEqual(draggedLines(columns, { column: true, at: 5 }), { column: true, first: 5, last: 5 });
  assert.deepEqual(draggedLines(columns, { column: false, at: 2 }), { column: false, first: 2, last: 2 });
  const wide = resizeLines(content, 'S', { column: true, first: 1, last: 3, size: 121 });
  assert.equal(wide.edits[0].range, 'B:D');
  wide.show(content);
  assert.deepEqual([content.sheets[0].cols[1].width, content.sheets[0].cols[3].width], [121, 121]);
  patchWorkbook(content, { sheets: [{ name: 'S', cells: [], columns: [[2, 4, wide.edits[0].width, false]] }] });
  assert.equal(content.sheets[0].cols[2].width, 121);
  const high = resizeLines(content, 'S', { column: false, first: 2, last: 2, size: 40 });
  assert.deepEqual(high.edits, [{ action: 'resize', sheet: 'S', range: '3:3', height: 30 }]);
});

test('a column the user made narrow is not widened again', () => {
  // 场景:很长的数字原本会让列自动放宽,用户把它拖窄,随后别处的修改让整份重新读一遍。
  // 期望:重读之后仍是拖过的宽度。回归表现:一保存就弹回原来的宽度。
  const cells = [[1, 1, 0, 'n', 123456789012345]];
  const content = workbook(cells);
  const own = content.sheets[0].cols[0]?.width;
  resizeLines(content, 'S', { column: true, first: 0, last: 0, size: 30 }).show(content);
  const again = buildWorkbook({ styles: LOOKS, date1904: false, sheets: [{ name: 'S', cells, rows: [], columns: [[1, 1, 30 / 7, false]] }] }, content);
  assert.ok(own > 60);
  assert.equal(again.sheets[0].cols[0].width, 30);
});

test('undo knows which cells changed', () => {
  // 场景:后台说动了两格,其中一格只是跟着算、内容没变。期望:只指向真正变了的那一格;只改列宽时指向那张表。
  const content = workbook([[1, 1, 0, 'n', 1], [3, 2, 0, 'n', 5]]);
  patchWorkbook(content, { sheets: [{ name: 'S', cells: [[1, 1, 0, 'n', 1], [3, 2, 0, 'n', 6]] }] });
  assert.deepEqual(content.touched, { sheet: 'S', range: { sri: 2, sci: 1, eri: 2, eci: 1 } });
  patchWorkbook(content, { sheets: [{ name: 'S', cells: [], columns: [[1, 1, 20, false]] }] });
  assert.deepEqual(content.touched, { sheet: 'S', range: undefined });
});

test('the AI can fill empty cells but not overwrite ones outside the selection', () => {
  // 场景:选中 A1:B1 让 AI 改,它写到右边和下面。期望:空格子可以填,已有内容的格子不许碰,整次不执行。
  const content = workbook([[1, 1, 0, 'n', 1], [1, 2, 0, 'n', 2], [2, 1, 0, 'n', 3]]);
  const { build } = sheetRequest(content.sheets[0], { sri: 0, sci: 0, eri: 0, eci: 1 });
  assert.deepEqual(build([{ action: 'set_cells', cell: 'B1', values: [[4, '=A1']] }]).edits, [{ action: 'set_cells', sheet: 'S', cell: 'B1', values: [[4, '=A1']] }]);
  assert.throws(() => build([{ action: 'set_cells', cell: 'A1', values: [[1], [2]] }]), /选区外面/);
  assert.throws(() => build([{ action: 'clear', range: 'A1:A2' }]), /选区外面/);
  assert.throws(() => build([{ action: 'delete_rows', range: '1:1' }]), /格式不对/);
  assert.throws(() => build([{ action: 'format', range: 'A1' }]), /格式不对/);
});

test('the AI changes only the selected words of a paragraph', () => {
  // 场景:选中第 2 段里的「二」两个字中的一个。期望:只换这一处;指向别的段落的指令不执行。
  const content = { paragraphs: [{ text: '第一段' }, { text: '第二段,第二次' }, { text: '第三段' }], styles: [] };
  const request = wordRequest(content, { first: 2, last: 2, selected: [4, 6], target: { paragraph: 2, match: '第二', start: 4 } });
  assert.deepEqual([request.content.selected, request.content.before, request.content.after], ['第二', '第一段', '第三段']);
  assert.deepEqual(request.build([{ action: 'replace_selection', text: '第 2 ' }]).edits, [{ action: 'set_text', paragraph: 2, text: '第二段,第 2 次' }]);
  assert.throws(() => request.build([{ action: 'set_text', paragraph: 3, text: '改别处' }]), /格式不对/);
});
