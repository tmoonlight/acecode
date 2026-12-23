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

  assert.match(controls, /label: '缩小'.*disabled: zoom <= OFFICE_PREVIEW_ZOOM_MIN.*onSelect: zoomOut/);
  assert.match(controls, /label: '放大'.*disabled: zoom >= OFFICE_PREVIEW_ZOOM_MAX.*onSelect: zoomIn/);
  assert.match(controls, /if \(!event\.ctrlKey\) return;/);
  assert.match(controls, /addEventListener\('wheel', onWheel, \{ passive: false, capture: true \}\)/);
  assert.doesNotMatch(controls, /Math\.round\(zoom \* 100\)|\{zoom\s*\*\s*100\}|100%/);
  assert.match(styles, /\.ace-office-preview-shell\s*\{[\s\S]*min-width:\s*0;[\s\S]*width:\s*100%;/);
});

run('Word preview keeps browser zoom centered on the visible viewport', () => {
  const wordPreview = source('../components/documents/WordPreview.jsx');
  const styles = source('../styles/globals.css');
  assert.match(wordPreview, /function WordPreview[\s\S]*useOfficePreviewZoom\(path, shellRef\)/);
  assert.match(wordPreview, /className="ace-side-docx-renderer"[^>]*style=\{\{ zoom \}\}/);
  assert.doesNotMatch(wordPreview, /100\s*\/\s*zoom/);
  assert.match(styles, /\.ace-side-docx-renderer\s*\{[\s\S]*width:\s*100%;/);
  assert.match(wordPreview, /ref=\{viewportRef\}[\s\S]*className="ace-side-docx-preview"/);
  // 只在第一次打开时自动适配,之后(自动更新、切回来)用 store 上记着的缩放。窗口改了大小时停下来以后才调整一次。
  assert.match(wordPreview, /timer = setTimeout\(settle, RESIZE_SETTLE_MS\)/);
  assert.match(wordPreview, /if \(view\.zoom\) setZoom\(view\.zoom\);[\s\S]*if \(view\.zoom\) return undefined;[\s\S]*wordFitZoom\(/);
  assert.match(wordPreview, /renderMenu\(content \? \[\.\.\.editing\.menu, \.\.\.officeZoomActions\(zoom, zoomIn, zoomOut\)\] : \[\]\)/);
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
