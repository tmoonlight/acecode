// Word 预览的放大缩小(docs/documents.md)。滚轮以鼠标指针为中心,菜单以画面中间为中心;窗口改了大小,停下来以后调整一次。
//
// 页面一直按原大排版,缩放只是整体变换:换一次不重新排版,每行的字和断页的位置也不会跟着变。
//   stage   滚动区里占位置的,大小是缩放以后的
//   holder  里面放原大的内容,按比例变换
// 滚动位置、缩放记在 store.view 上:自动更新、切走页签再回来都接着看原来的地方。
//   { top, left, zoom, own, room }  own:用户自己放大缩小过;room:上次定缩放时看得见的宽度。
import { useCallback, useEffect, useRef } from 'react';
import { fitWordZoom, resizedWordZoom, scrollAround, stepWordZoom, wheelWordZoom } from '../../lib/documents/wordZoom.js';

const RESIZE_SETTLE_MS = 300;
const PAPER_GAP = 60; // 第一张纸上下的空

// Chromium 里普通元素一变换,字就丢掉 ClearType,100% 缩放的屏幕上看着发虚;放在 SVG 里变换的不会。
// WebKit 画不对 SVG 里定了位的内容,用普通元素(macOS 本来就没有 ClearType)。
// 事件监听不要加在这两个元素上:SVG 元素有了焦点事件的监听就会自己抢焦点。
export const WORD_STAGE = /Chrom(e|ium)\//.test(globalThis.navigator?.userAgent) ? ['svg', 'foreignObject'] : ['div', 'div'];

export function useWordZoom({ store, content, shellRef, viewportRef, holderRef, onLayout }) {
  const latest = useRef(null);
  latest.current = { store, content, onLayout };

  // 按 zoom 摆好。返回内容原来的宽。
  const scale = useCallback((zoom) => {
    const { offsetWidth: width, offsetHeight: height } = latest.current.content.host;
    const holder = holderRef.current;
    Object.assign(holder.style, { width: `${width}px`, height: `${height}px`, transform: `scale(${zoom})` });
    Object.assign(holder.parentElement.style, { width: `${width * zoom}px`, height: `${height * zoom}px` });
    return width;
  }, [holderRef]);

  // 换成 next,point 下面的内容留在原处。
  const zoomTo = useCallback((next, point) => {
    const { view } = latest.current.store;
    const viewport = viewportRef.current;
    const { scrollLeft: left, scrollTop: top } = viewport;
    const width = scale(next);
    const room = viewport.clientWidth;
    const scroll = scrollAround({ left, top, zoom: view.zoom || next }, next, point, { width, room });
    viewport.scrollTo(scroll.left, scroll.top);
    Object.assign(view, { zoom: next, room, top: viewport.scrollTop, left: viewport.scrollLeft });
    latest.current.onLayout();
  }, [scale, viewportRef]);

  // 按现在的大小定缩放,还看着原来的地方。面板没展开时量不出大小,什么都不做。
  const adapt = useCallback(() => {
    const { store: { view }, content: { host } } = latest.current;
    const { clientWidth: width, clientHeight: height } = viewportRef.current;
    const paper = host.querySelector('.ace-word-sheet') ?? host.querySelector('section'); // 断成几张纸的,按一张算
    const fit = fitWordZoom({ width, height }, { width: host.offsetWidth, height: (paper?.offsetHeight ?? 0) + PAPER_GAP });
    if (fit) zoomTo(resizedWordZoom(view, width, fit), { x: width / 2, y: 0 });
  }, [viewportRef, zoomTo]);

  // 放上新内容以后:照原来的滚动位置和缩放摆好。
  const show = useCallback(() => {
    const { top, left, zoom } = latest.current.store.view;
    if (zoom) {
      scale(zoom);
      viewportRef.current.scrollTo(left, top);
    }
    adapt();
  }, [adapt, scale, viewportRef]);

  const zoomBy = useCallback((next, point) => {
    const { view } = latest.current.store ?? {};
    if (!view?.zoom) return;
    const zoom = next(view.zoom);
    if (zoom === view.zoom) return;
    view.own = true;
    zoomTo(zoom, point);
  }, [zoomTo]);
  const step = useCallback((direction) => {
    const { clientWidth, clientHeight } = viewportRef.current;
    zoomBy((zoom) => stepWordZoom(zoom, direction), { x: clientWidth / 2, y: clientHeight / 2 });
  }, [viewportRef, zoomBy]);

  useEffect(() => {
    const shell = shellRef.current;
    const onWheel = (event) => {
      if (!event.ctrlKey) return;
      event.preventDefault();
      event.stopPropagation();
      if (!latest.current.content || !event.deltaY) return;
      const box = viewportRef.current.getBoundingClientRect();
      const inside = (value, size) => Math.min(size, Math.max(0, value)); // 指针在格式条上时以画面的边为准
      zoomBy((zoom) => wheelWordZoom(zoom, event.deltaY), { x: inside(event.clientX - box.left, box.width), y: inside(event.clientY - box.top, box.height) });
    };
    shell.addEventListener('wheel', onWheel, { passive: false, capture: true });
    return () => shell.removeEventListener('wheel', onWheel, true);
  }, [shellRef, viewportRef, zoomBy]);

  useEffect(() => {
    if (!content) return undefined;
    const { view } = store;
    let timer = 0;
    // 拖动窗口的过程中不调整,停下来以后调整一次。
    const settle = () => { if (!view.own || view.room !== viewportRef.current.clientWidth) adapt(); };
    const resized = new ResizeObserver(() => {
      clearTimeout(timer);
      timer = setTimeout(settle, RESIZE_SETTLE_MS);
    });
    resized.observe(viewportRef.current);
    const grown = new ResizeObserver(() => { if (view.zoom && content.host.offsetWidth) scale(view.zoom); }); // 打字多出一行
    grown.observe(content.host);
    return () => {
      clearTimeout(timer);
      resized.disconnect();
      grown.disconnect();
    };
  }, [adapt, content, scale, store, viewportRef]);

  return { show, step };
}
