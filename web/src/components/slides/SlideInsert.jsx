// 工具栏里的插入:文本框、形状、图片、表格、图表。
import { useRef, useState } from 'react';
import { insertChart, insertTable } from '../../lib/slides/actions.js';
import { VsIcon } from '../Icon.jsx';
import { SlideButton, SlidePopover } from './SlideControls.jsx';

const SHAPES = Object.freeze([
  ['rect', 'ShapeRectangle', '矩形'], ['roundRect', 'ShapeRounded', '圆角矩形'], ['ellipse', 'ShapeEllipse', '椭圆'],
  ['triangle', 'ShapeTriangle', '三角形'], ['diamond', 'ShapeDiamond', '菱形'], ['rightArrow', 'ShapeArrow', '右箭头'],
  ['chevron', 'ShapeChevron', 'V 形箭头'], ['star5', 'ShapeStar', '五角星'],
]);
const CHARTS = Object.freeze([
  ['column', 'ChartColumn', '柱形图'], ['bar', 'ChartBar', '条形图'], ['line', 'ChartLine', '折线图'],
  ['area', 'ChartArea', '面积图'], ['pie', 'ChartPie', '饼图'], ['doughnut', 'ChartDoughnut', '圆环图'],
]);
const GRID = 8;

function TablePicker({ onPick }) {
  const [size, setSize] = useState([3, 3]);
  const [rows, columns] = size;
  return (
    <div className="ace-slide-table-picker">
      <div role="grid" aria-label="表格大小">
        {Array.from({ length: GRID * GRID }, (_, i) => {
          const row = Math.floor(i / GRID) + 1;
          const column = (i % GRID) + 1;
          return (
            <button key={i} type="button" aria-label={`${row} 行 ${column} 列`} data-on={row <= rows && column <= columns}
              onPointerEnter={() => setSize([row, column])} onFocus={() => setSize([row, column])} onClick={() => onPick(row, column)} />
          );
        })}
      </div>
      <p>{rows} × {columns}</p>
    </div>
  );
}

export function SlideInsert({ store, onPicture }) {
  const pictureRef = useRef(null);
  const blocked = !!store.review;
  return (
    <>
      <SlideButton icon="TextBox" label="插入文本框" disabled={blocked} onClick={() => store.insertTextBox('文字')} />
      <SlidePopover label="插入形状" width={156} disabled={blocked} trigger={<VsIcon name="Shapes" size={16} />}>
        {(close) => (
          <div className="ace-slide-shapes">
            {SHAPES.map(([geometry, icon, label]) => (
              <SlideButton key={geometry} icon={icon} label={label} onClick={() => { close(); store.insertShape(geometry); }} />
            ))}
          </div>
        )}
      </SlidePopover>
      <SlideButton icon="Image" label="插入图片" disabled={blocked} onClick={() => pictureRef.current.click()} />
      <input ref={pictureRef} type="file" accept="image/png,image/jpeg,image/gif" hidden onChange={(event) => {
        const [file] = event.target.files;
        event.target.value = '';
        onPicture(file);
      }} />
      <SlidePopover label="插入表格" width={196} disabled={blocked} trigger={<VsIcon name="Table" size={16} />}>
        {(close) => <TablePicker onPick={(rows, columns) => { close(); void insertTable(store, rows, columns); }} />}
      </SlidePopover>
      <SlidePopover label="插入图表" width={124} disabled={blocked} trigger={<VsIcon name="ChartColumn" size={16} />}>
        {(close) => (
          <div className="ace-slide-shapes is-charts">
            {CHARTS.map(([kind, icon, label]) => (
              <SlideButton key={kind} icon={icon} label={label} onClick={() => { close(); void insertChart(store, kind); }} />
            ))}
          </div>
        )}
      </SlidePopover>
    </>
  );
}
