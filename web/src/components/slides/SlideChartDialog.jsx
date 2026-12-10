// 编辑图表数据:一张小表格。可以从 Excel 整块贴进来。
import { useEffect, useState } from 'react';
import { readChart, setChartData } from '../../lib/slides/actions.js';
import { chartFromGrid, gridFromChart, pasteIntoGrid } from '../../lib/slides/chartGrid.js';
import { Modal } from '../Modal.jsx';
import { SlideButton } from './SlideControls.jsx';

export function SlideChartDialog({ store, shape, onClose }) {
  const [grid, setGrid] = useState(null);
  const [problem, setProblem] = useState('');
  const [bad, setBad] = useState(null);

  useEffect(() => {
    let alive = true;
    readChart(store, shape).then(
      (data) => { if (alive) setGrid(gridFromChart(data)); },
      () => { if (alive) setProblem('这种图表还不能在这里改数据'); },
    );
    return () => { alive = false; };
  }, [shape, store]);

  const write = (next) => { setGrid(next); setBad(null); };
  const setCell = (row, column, value) => write(grid.map((line, y) => (y === row ? line.map((cell, x) => (x === column ? value : cell)) : line)));
  const submit = (event) => {
    event.preventDefault();
    const { data, bad: wrong } = chartFromGrid(grid);
    if (wrong) { setBad(wrong); return; }
    onClose();
    void setChartData(store, shape, data);
  };
  return (
    <Modal onClose={onClose} width={640} labelledBy="ace-slide-chart-title">
      <form className="ace-slide-chart" onSubmit={submit}>
        <h2 id="ace-slide-chart-title">图表数据</h2>
        {problem && <p role="alert">{problem}</p>}
        {grid && (
          <div className="ace-slide-chart-grid">
            <table>
              <tbody>
                {grid.map((line, row) => (
                  <tr key={row}>
                    {line.map((cell, column) => (
                      <td key={column}>
                        {(row > 0 || column > 0) && (
                          <input value={cell} aria-invalid={bad?.[0] === row && bad?.[1] === column}
                            aria-label={row === 0 ? `系列 ${column}` : column === 0 ? `类别 ${row}` : `第 ${row} 行第 ${column} 列`}
                            onChange={(event) => setCell(row, column, event.target.value)}
                            onPaste={(event) => {
                              const text = event.clipboardData.getData('text/plain');
                              if (!/[\t\n]/.test(text.trim())) return;
                              event.preventDefault();
                              write(pasteIntoGrid(grid, row, column, text));
                            }} />
                        )}
                      </td>
                    ))}
                    {row === 0 && (
                      <td><SlideButton icon="Add" label="加一列" onClick={() => write(grid.map((cells) => [...cells, '']))} /></td>
                    )}
                    {row > 0 && grid.length > 2 && (
                      <td><SlideButton icon="Close" label="删除这一行" onClick={() => write(grid.filter((_, y) => y !== row))} /></td>
                    )}
                  </tr>
                ))}
                <tr>
                  <td><SlideButton icon="Add" label="加一行" onClick={() => write([...grid, grid[0].map(() => '')])} /></td>
                  {grid[0].slice(1).map((_, i) => (
                    <td key={i}>
                      {grid[0].length > 2 && (
                        <SlideButton icon="Close" label="删除这一列" onClick={() => write(grid.map((cells) => cells.filter((_2, x) => x !== i + 1)))} />
                      )}
                    </td>
                  ))}
                </tr>
              </tbody>
            </table>
          </div>
        )}
        <footer>
          <button type="button" className="ace-slide-plain" onClick={onClose}>取消</button>
          <button type="submit" className="ace-slide-primary" data-ace-dialog-primary="true" disabled={!grid}>确定</button>
        </footer>
      </form>
    </Modal>
  );
}
