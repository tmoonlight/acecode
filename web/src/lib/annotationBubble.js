// 批注气泡:圆和尖角是同一条轮廓,圆心在原点,尖角默认朝下。放好圆心以后只靠旋转指向原文,编号不跟着转。
export const ANNOTATION_BUBBLE_PATH = 'M0 17Q-4.86 9.55 -7.43 6.69A10 10 0 1 1 7.43 6.69Q4.86 9.55 0 17Z';
export const ANNOTATION_BUBBLE_SIZE = 20; // 圆的直径
const TIP = 17; // 尖角到圆心
const EDGE = 12; // 圆心离边框至少这么远(圆加白边)

const clamp = (value, low, high) => Math.min(Math.max(value, low), Math.max(low, high));

// 圆心在 center 时,尖角指向 area 上离它最近的一点要转多少度。
export function annotationBubbleAngle(center, area) {
  const dx = clamp(center.x, area.left, area.left + area.width) - center.x;
  const dy = clamp(center.y, area.top, area.top + area.height) - center.y;
  return dx || dy ? Math.round(Math.atan2(-dx, dy) * 180 / Math.PI) : 0;
}

// 贴着 area 的哪里放:先是边上的一点(占宽、高的几分之几),再是从这一点往哪个方向退到圆心。
const SPOTS = [
  [1, 0, 1, -1], [1, 1, 1, 1], [0, 0, -1, -1], [0, 1, -1, 1],
  [1, 0.5, 1, 0], [0, 0.5, -1, 0], [0.5, 0, 0, -1], [0.5, 1, 0, 1],
];

// 给 whole 找一个放气泡的圆心:尖角正好落在边上,不出 frame,不压着 taken 里已经放好的。都放不下时用第一个位置,挪进框里。
export function placeAnnotationBubble(whole, frame, taken = []) {
  const left = Math.max(0, whole.left);
  const top = Math.max(0, whole.top);
  const area = {
    left, top,
    width: Math.max(0, Math.min(frame.width, whole.left + whole.width) - left),
    height: Math.max(0, Math.min(frame.height, whole.top + whole.height) - top),
  };
  const centers = SPOTS.map(([across, down, dx, dy]) => {
    const step = TIP / Math.hypot(dx, dy);
    return { x: area.left + area.width * across + dx * step, y: area.top + area.height * down + dy * step };
  });
  const inside = ({ x, y }) => x >= EDGE && y >= EDGE && x <= frame.width - EDGE && y <= frame.height - EDGE;
  const free = ({ x, y }) => taken.every((other) => Math.hypot(other.x - x, other.y - y) >= EDGE * 2);
  const center = centers.find((spot) => inside(spot) && free(spot))
    ?? { x: clamp(centers[0].x, EDGE, frame.width - EDGE), y: clamp(centers[0].y, EDGE, frame.height - EDGE) };
  return { ...center, angle: annotationBubbleAngle(center, area) };
}

// items 里每一项的 areas 是它在 frame 里的几块。看不见的去掉,其余各配一个气泡。
export function placeAnnotationMarks(items, frame) {
  const placed = [];
  return items.flatMap((item) => {
    const areas = item.areas.filter(({ left, top, width, height }) => top < frame.height && top + height > 0 && left < frame.width && left + width > 0);
    if (!areas.length) return [];
    const place = placeAnnotationBubble(firstLineArea(areas), frame, placed);
    placed.push(place);
    return [{ ...item, areas, place }];
  });
}

// 选中的内容折成几行时,气泡指向第一行。同一行里字体不同的几段合成一块。
export function firstLineArea(areas) {
  const [first] = areas;
  const middle = first.top + first.height / 2;
  const line = areas.filter((area) => area.top <= middle && area.top + area.height >= middle);
  const left = Math.min(...line.map((area) => area.left));
  const top = Math.min(...line.map((area) => area.top));
  return {
    left, top,
    width: Math.max(...line.map((area) => area.left + area.width)) - left,
    height: Math.max(...line.map((area) => area.top + area.height)) - top,
  };
}
