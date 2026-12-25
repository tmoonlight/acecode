// 缩略图栏里两页之间的缝。第 0 条在最前面,第 n 条在第 n 页后面。
const EDGE_PX = 2; // 缝只有十来个像素,缩略图最边上的一点也算进去,好点中

// spans:每个缩略图占的 [起点, 终点],按先后;at 落在缩略图上返回 null。
export function gapIn(spans, at) {
  const next = spans.findIndex(([, end]) => at <= end - EDGE_PX);
  if (next < 0) return spans.length;
  return at < spans[next][0] + EDGE_PX ? next : null;
}

// 面板窄时缩略图横排,看左右而不是上下。
export const isRow = (list) => getComputedStyle(list).display === 'flex';

export function gapAt(list, { x, y }) {
  const row = isRow(list);
  return gapIn([...list.children].map((item) => {
    const page = item.lastElementChild.getBoundingClientRect();
    return row ? [item.firstElementChild.getBoundingClientRect().left, page.right] : [page.top, page.bottom];
  }), row ? x : y);
}
