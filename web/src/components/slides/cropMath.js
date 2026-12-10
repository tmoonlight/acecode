// 拖裁剪框时四边各切掉多少(占原图的比例)。
const SMALLEST = 0.02; // 至少留下原图的这么多

// 按下时的裁剪 from 拖了 dx / dy(占原图的比例)之后。mode 是边或角,空串是移动原图。
export function dragCrop(from, mode, dx, dy) {
  const next = { ...from };
  const within = (value, low, high) => Math.min(high, Math.max(low, value));
  if (!mode) {
    const x = within(dx, -from.right, from.left);
    const y = within(dy, -from.bottom, from.top);
    return { left: from.left - x, right: from.right + x, top: from.top - y, bottom: from.bottom + y };
  }
  if (mode.includes('w')) next.left = within(from.left + dx, 0, 1 - from.right - SMALLEST);
  if (mode.includes('e')) next.right = within(from.right - dx, 0, 1 - from.left - SMALLEST);
  if (mode.includes('n')) next.top = within(from.top + dy, 0, 1 - from.bottom - SMALLEST);
  if (mode.includes('s')) next.bottom = within(from.bottom - dy, 0, 1 - from.top - SMALLEST);
  return next;
}
