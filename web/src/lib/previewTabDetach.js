// 右侧面板在主窗口里时,把任意页签拖到主窗口外面松手 = 把整个面板拉出成独立窗口
// (与页签栏上「在新窗口中打开」相同,见 docs/web-chat/panel-window.md「拖出页签」)。

// 指针越出页面边缘这么多才算到了窗口外:贴着窗口边松手(比如往最右排序时多拖了几像素)
// 仍按排序处理。Windows 窗口四周本来就有一圈约 8px 看不见的缩放边。
export const PREVIEW_TAB_DETACH_MARGIN_PX = 8;

function finiteNumber(value) {
  const number = Number(value);
  return Number.isFinite(number) ? number : null;
}

// point:指针事件(clientX / clientY,页面坐标);viewport:{ width, height },页面可见区域的大小。
// 页面铺满整个窗口(桌面壳、浏览器弹出窗口都是),所以越出页面就是到了窗口外。
export function pointerOutsideWindow(point, viewport, margin = PREVIEW_TAB_DETACH_MARGIN_PX) {
  const x = finiteNumber(point?.clientX);
  const y = finiteNumber(point?.clientY);
  const width = finiteNumber(viewport?.width);
  const height = finiteNumber(viewport?.height);
  if (x === null || y === null || width === null || height === null) return false;
  if (width <= 0 || height <= 0) return false;
  const edge = Math.max(0, finiteNumber(margin) ?? 0);
  return x < -edge || y < -edge || x > width + edge || y > height + edge;
}

// 新窗口左上角的屏幕坐标:让被拖的页签留在指针下面(面板窗口的页签栏就在窗口最上面)。
// point:松手时的指针事件(screenX / screenY);grab:按下时指针在页签里的位置(offsetX / offsetY)。
// 拿不到屏幕坐标时返回 null,由浏览器 / 桌面壳按平时的规则摆放。
export function detachedPanelWindowPosition(point, grab) {
  const screenX = finiteNumber(point?.screenX);
  const screenY = finiteNumber(point?.screenY);
  if (screenX === null || screenY === null) return null;
  const offsetX = Math.max(0, finiteNumber(grab?.offsetX) ?? 0);
  const offsetY = Math.max(0, finiteNumber(grab?.offsetY) ?? 0);
  return { left: Math.round(screenX - offsetX), top: Math.round(screenY - offsetY) };
}
