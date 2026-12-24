import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';

function source(relativePath) {
  return readFileSync(new URL(relativePath, import.meta.url), 'utf8');
}

function run(name, fn) {
  try {
    fn();
    console.log(`[pass] ${name}`);
  } catch (error) {
    console.error(`[fail] ${name}`);
    throw error;
  }
}

run('Office previews share bounded zoom menu actions and native Ctrl-wheel capture', () => {
  const controls = source('../components/OfficePreviewControls.jsx');
  const styles = source('../styles/globals.css');

  assert.match(controls, /label: '缩小'.*disabled: zoom <= min.*onSelect: zoomOut/);
  assert.match(controls, /label: '放大'.*disabled: zoom >= max.*onSelect: zoomIn/);
  assert.match(controls, /if \(!event\.ctrlKey\) return;/);
  assert.match(controls, /addEventListener\('wheel', onWheel, \{ passive: false, capture: true \}\)/);
  assert.doesNotMatch(controls, /Math\.round\(zoom \* 100\)|\{zoom\s*\*\s*100\}|100%/);
  assert.match(styles, /\.ace-office-preview-shell\s*\{[\s\S]*min-width:\s*0;[\s\S]*width:\s*100%;/);
});

// 放大缩小是对排好的页面整体变换。回归:以前改的是 CSS zoom,每滚一格整篇重排一遍,滚动位置也不跟着换算,30 页的文档一滚就跳走几页。
run('Word preview scales the laid out pages instead of laying them out again', () => {
  const wordPreview = source('../components/documents/WordPreview.jsx');
  const zoom = source('../components/documents/useWordZoom.js');
  const flow = source('./documents/wordFlow.js');
  assert.match(wordPreview, /ref=\{viewportRef\}[\s\S]*className="ace-side-docx-preview"/);
  assert.doesNotMatch(wordPreview + zoom, /style\.zoom|style=\{\{ zoom/);
  assert.doesNotMatch(zoom, /layoutWord/);
  assert.match(zoom, /transform: `scale\(\$\{zoom\}\)`/);
  // Chromium 里普通元素一变换字就丢 ClearType,放在 SVG 里的不会;SVG 元素上挂了焦点监听会抢焦点,监听挂在里面的 div 上。
  assert.match(zoom, /Chrom\(e\|ium\)[\s\S]*'svg', 'foreignObject'/);
  assert.match(wordPreview, /<Holder ref=\{holderRef\}[^>]*>\s*<div ref=\{hostRef\}/);
  // 断页按原大量,与正看着的缩放无关。
  assert.match(flow, /holder\.transform = 'none'/);
  // 窗口改了大小,停下来以后才调整一次。
  assert.match(zoom, /timer = setTimeout\(settle, RESIZE_SETTLE_MS\)/);
  assert.match(wordPreview, /officeZoomActions\(store\.view\?\.zoom \?\? 1, \(\) => step\(1\), \(\) => step\(-1\), WORD_ZOOM_LIMITS\)/);
});

run('Spreadsheet resize and zoom reload canvas plus native scrollbar geometry', () => {
  const grid = source('./documents/sheetGrid.js');
  const preview = source('../components/documents/SheetPreview.jsx');
  assert.match(grid, /officePreviewLogicalSize\(host\.clientWidth, zoom\(\), MIN_VIEW\)/);
  assert.match(grid, /officePreviewLogicalSize\(host\.clientHeight, zoom\(\), MIN_VIEW\)/);
  assert.match(grid, /root\.style\.zoom = String\(zoom\(\)\)/);
  assert.match(grid, /sheet\.reload\(\)/);
  assert.match(preview, /new ResizeObserver\(\(\) => grid\.resize\(\)\)/);
  assert.doesNotMatch(grid, /reRender/);
  assert.doesNotMatch(grid, /overflow-x|scrollLeft/);
});
