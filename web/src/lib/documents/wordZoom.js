// Word 预览的缩放:页面照原大排好以后整体放大缩小(transform),不重新排版。这里只算数,不碰页面。
export const WORD_ZOOM_LIMITS = [0.1, 5]; // 与 Word 相同
const FIRST_ZOOM_MAX = 2; // 刚打开时最多放到这么大
const NOTCH = 1.1; // 滚轮一格、菜单点一下
const NOTCH_DELTA = 50; // 滚轮一格至少这么多;触控板双指缩放发来的是许多很小的数
const PINCH_RATE = 0.01;

const clamp = (value) => Math.min(WORD_ZOOM_LIMITS[1], Math.max(WORD_ZOOM_LIMITS[0], value));

export const stepWordZoom = (zoom, direction) => clamp(zoom * NOTCH ** direction);

export const wheelWordZoom = (zoom, deltaY) => (Math.abs(deltaY) < NOTCH_DELTA
  ? clamp(zoom * Math.exp(-deltaY * PINCH_RATE)) : stepWordZoom(zoom, -Math.sign(deltaY)));

// 一整张纸正好放得下的缩放。view 是看得见的范围,paper 是最宽的那一页和第一张纸的高(都连着四周的空)。量不出大小时是 0。
export function fitWordZoom(view, paper) {
  if (!(Math.min(view.width, view.height, paper.width, paper.height) > 0)) return 0;
  const fit = Math.min(FIRST_ZOOM_MAX, view.width / paper.width, view.height / paper.height);
  return clamp(Math.floor(fit * 1000) / 1000);
}

// 页面左边留多少空:放得下就居中,放不下就从最左边开始,左半边才滚动得到。
export const wordInset = (room, width) => Math.max(0, (room - width) / 2);

// 从 zoom 换到 next,point(看得见的范围里的一点)下面的内容留在原处,滚动位置应该是多少。width 是没缩放时的宽。
export function scrollAround({ left, top, zoom }, next, point, { width, room }) {
  const inset = (value) => wordInset(room, width * value);
  return {
    left: (point.x + left - inset(zoom)) / zoom * next + inset(next) - point.x,
    top: (point.y + top) / zoom * next - point.y,
  };
}

// 窗口或面板改了大小以后的缩放。没自己放大缩小过的仍是一整张纸;自己调过的跟着宽度变,看得见多宽的一截不变。
export function resizedWordZoom({ zoom, own, room }, width, fit) {
  if (!own) return fit;
  return room ? clamp(zoom * width / room) : zoom;
}
