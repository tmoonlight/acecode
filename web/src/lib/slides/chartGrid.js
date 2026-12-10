// 图表数据的表格:第一行是系列名,第一列是分类。编辑时全是文字,确定时再换成数字。
export function gridFromChart({ categories, series }) {
  const text = (value) => (value === null || value === undefined ? '' : String(value));
  return [
    ['', ...series.map((item) => item.name)],
    ...categories.map((name, row) => [name, ...series.map((item) => text(item.values[row]))]),
  ];
}

// 中文输入法常打出的全角数字、千分位和百分号都认;认不出返回 undefined,空格子是 null。
export function parseNumber(text) {
  const plain = String(text).normalize('NFKC').replace(/[,\s]/g, '');
  if (!plain) return null;
  const percent = plain.endsWith('%');
  const number = Number(percent ? plain.slice(0, -1) : plain);
  return Number.isFinite(number) ? (percent ? number / 100 : number) : undefined;
}

// 返回 { data } 或 { bad: [行, 列] }。末尾整行整列都空的不算。
export function chartFromGrid(grid) {
  const empty = (value) => !String(value ?? '').trim();
  let rows = grid.length;
  let columns = grid[0].length;
  while (rows > 2 && grid[rows - 1].every(empty)) rows -= 1;
  while (columns > 2 && grid.slice(0, rows).every((row) => empty(row[columns - 1]))) columns -= 1;
  const series = [];
  for (let column = 1; column < columns; column += 1) {
    const values = [];
    for (let row = 1; row < rows; row += 1) {
      const value = parseNumber(grid[row][column]);
      if (value === undefined) return { bad: [row, column] };
      values.push(value);
    }
    series.push({ name: grid[0][column].trim(), values });
  }
  return { data: { categories: grid.slice(1, rows).map((row) => row[0].trim()), series } };
}

// 从 Excel 复制来的一块,从某一格开始填;装不下就加行加列。
export function pasteIntoGrid(grid, row, column, text, maxColumns = Infinity) {
  const block = String(text).replace(/\r\n?/g, '\n').replace(/\n$/, '').split('\n').map((line) => line.split('\t'));
  const width = Math.min(maxColumns, Math.max(grid[0].length, column + Math.max(...block.map((line) => line.length))));
  const height = Math.max(grid.length, row + block.length);
  return Array.from({ length: height }, (_, y) => Array.from({ length: width }, (_2, x) => (
    block[y - row]?.[x - column] ?? grid[y]?.[x] ?? '')));
}
