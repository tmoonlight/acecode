// 拖单元格的边线改列宽、行高:每条边线都能拖,不只是表头上的(docs/documents.md)。
import { useEffect, useRef } from 'react';

const SMALLEST = { column: 16, row: 12 };
const STARTS = 2; // 挪了这么远才算拖,不然是点了一下格子

export function useSheetResize({ hostRef, gridRef, onResize }) {
  const done = useRef(null);
  done.current = onResize;

  useEffect(() => {
    const host = hostRef.current;
    let stop = null;
    let replaying = false;
    const borderAt = (event) => (event.target.closest?.('.x-spreadsheet-overlayer') && gridRef.current?.borderAt(event.clientX, event.clientY)) || null;
    const point = (border) => {
      if (border) host.dataset.sheetBorder = border.column ? 'column' : 'row';
      else delete host.dataset.sheetBorder;
    };

    const onDown = (event) => {
      if (replaying || event.button !== 0 || event.shiftKey) return;
      const border = borderAt(event);
      if (!border) return;
      event.stopImmediatePropagation(); // 不选中格子
      const { target, clientX, clientY, detail, ctrlKey, metaKey } = event;
      const line = document.createElement('div');
      line.className = 'ace-sheet-resize-line';
      line.dataset.side = border.column ? 'column' : 'row';
      line.style[border.column ? 'height' : 'width'] = `${border.length}px`;
      let size = border.size;
      const onMove = (moved) => {
        const by = border.column ? moved.clientX - clientX : moved.clientY - clientY;
        if (!line.isConnected && Math.abs(by) < STARTS) return;
        size = Math.max(SMALLEST[line.dataset.side], Math.round(border.size + by / border.scale));
        line.style[border.column ? 'left' : 'top'] = `${border.edge + (size - border.size) * border.scale}px`;
        if (!line.isConnected) host.append(line);
      };
      const onUp = () => {
        const dragged = line.isConnected;
        stop();
        if (dragged) {
          if (size !== border.size) done.current(border, size);
          return;
        }
        replaying = true;
        target.dispatchEvent(new MouseEvent('mousedown', { bubbles: true, cancelable: true, view: window, buttons: 1, clientX, clientY, detail, ctrlKey, metaKey }));
        replaying = false;
      };
      const onKey = (pressed) => {
        if (pressed.key !== 'Escape') return;
        pressed.preventDefault();
        pressed.stopPropagation();
        stop();
      };
      stop = () => {
        window.removeEventListener('mousemove', onMove, true);
        window.removeEventListener('mouseup', onUp, true);
        window.removeEventListener('keydown', onKey, true);
        line.remove();
        stop = null;
      };
      window.addEventListener('mousemove', onMove, true);
      window.addEventListener('mouseup', onUp, true);
      window.addEventListener('keydown', onKey, true);
    };
    const onHover = (event) => { if (!stop && event.buttons === 0) point(borderAt(event)); };
    const onLeave = () => { if (!stop) point(null); };
    const onDouble = (event) => { if (event.target.closest?.('.x-spreadsheet-overlayer')) gridRef.current?.showHiddenAt(event.clientX, event.clientY); };

    host.addEventListener('mousedown', onDown, true);
    host.addEventListener('mousemove', onHover, true);
    host.addEventListener('mouseleave', onLeave);
    host.addEventListener('dblclick', onDouble);
    return () => {
      stop?.();
      host.removeEventListener('mousedown', onDown, true);
      host.removeEventListener('mousemove', onHover, true);
      host.removeEventListener('mouseleave', onLeave);
      host.removeEventListener('dblclick', onDouble);
    };
  }, [gridRef, hostRef]);
}
