import assert from 'node:assert/strict';
import * as XLSX from 'xlsx';
import {
  parseCsvText,
  parseWorkbookArrayBuffer,
  workbookToXSpreadsheetData,
  worksheetToXSpreadsheetData,
} from './officePreview.js';

run('CSV preview keeps identifiers, quotes, line breaks and formulas literal', () => {
  const [sheet] = parseCsvText('\uFEFF编号,说明,原文,\r\n001,"中文, ""引号""\r\n第二行",=A2,\r\n\r\n,2026-01-02,12345678901234567890,');
  assert.equal(sheet.rows.len, 4);
  assert.equal(sheet.cols.len, 4);
  assert.equal(sheet.rows[0].cells[0].text, '编号');
  assert.equal(sheet.rows[1].cells[0].text, '001');
  assert.equal(sheet.rows[1].cells[1].text, '中文, "引号"\r\n第二行');
  assert.equal(sheet.rows[1].cells[2].text, '=A2');
  assert.equal(sheet.rows[2], undefined);
  assert.equal(sheet.rows[3].cells[1].text, '2026-01-02');
  assert.equal(sheet.rows[3].cells[2].text, '12345678901234567890');
});

run('CSV preview handles empty and ragged rows without interpreting other formats', () => {
  assert.deepEqual(parseCsvText('')[0].rows, { len: 1 });
  const [sheet] = parseCsvText('<tag>,one\n,,\r""," a ","b",\r\n');
  assert.equal(sheet.rows.len, 3);
  assert.equal(sheet.cols.len, 4);
  assert.equal(sheet.rows[0].cells[0].text, '<tag>');
  assert.equal(sheet.rows[2].cells[1].text, ' a ');
  assert.throws(() => parseCsvText('a,"incomplete'), /引号/);
  assert.throws(() => parseCsvText('a,"closed"extra"'), /多余字符/);
});

function run(name, fn) {
  try {
    fn();
    console.log(`[pass] ${name}`);
  } catch (err) {
    console.error(`[fail] ${name}`);
    throw err;
  }
}

async function runAsync(name, fn) {
  try {
    await fn();
    console.log(`[pass] ${name}`);
  } catch (err) {
    console.error(`[fail] ${name}`);
    throw err;
  }
}

run('worksheetToXSpreadsheetData maps cells, columns, and merges', () => {
  const worksheet = {
    '!ref': 'A1:C3',
    A1: { v: 'Name' },
    B1: { v: 'Score' },
    A2: { v: 'Ada' },
    B2: { v: 42, w: '42' },
    C3: { f: 'SUM(B2:B2)' },
    '!cols': [{ wch: 18 }],
    '!merges': [{ s: { r: 0, c: 0 }, e: { r: 0, c: 1 } }],
  };

  const sheet = worksheetToXSpreadsheetData('Results', worksheet);

  assert.equal(sheet.name, 'Results');
  assert.equal(sheet.rows.len, 3);
  assert.equal(sheet.cols.len, 3);
  assert.equal(sheet.rows[0].cells[0].text, 'Name');
  assert.equal(sheet.rows[1].cells[1].text, '42');
  // 没有存着结果的公式:留着空白或拿别的引擎去算都会误导人。原文另外留着,引用给 AI 时要写。
  assert.deepEqual([sheet.rows[2].cells[2].text, sheet.rows[2].cells[2].pending], ['待重算', true]);
  assert.equal(sheet.rows[2].cells[2].formula, 'SUM(B2:B2)');
  assert.equal('formula' in sheet.rows[1].cells[1], false);
  assert.equal(sheet.merges[0], 'A1:B1');
  assert.equal(sheet.cols[0].width >= 126, true);
});

run('workbookToXSpreadsheetData preserves sheet order and empty workbooks', () => {
  const workbook = {
    SheetNames: ['First', 'Second'],
    Sheets: {
      First: { '!ref': 'A1:A1', A1: { v: 'a' } },
      Second: { '!ref': 'A1:A1', A1: { v: 'b' } },
    },
  };

  assert.deepEqual(
    workbookToXSpreadsheetData(workbook).map((sheet) => sheet.name),
    ['First', 'Second'],
  );
  assert.equal(workbookToXSpreadsheetData({}).length, 1);
});

await runAsync('parseWorkbookArrayBuffer parses xlsx buffers for preview', async () => {
  const workbook = XLSX.utils.book_new();
  const worksheet = XLSX.utils.aoa_to_sheet([
    ['Name', 'Score'],
    ['Ada', 42],
  ]);
  XLSX.utils.book_append_sheet(workbook, worksheet, 'Scores');
  const buffer = XLSX.write(workbook, { type: 'array', bookType: 'xlsx' });

  const data = parseWorkbookArrayBuffer(buffer);

  assert.equal(data[0].name, 'Scores');
  assert.equal(data[0].rows[0].cells[0].text, 'Name');
  assert.equal(data[0].rows[1].cells[1].text, '42');
});
