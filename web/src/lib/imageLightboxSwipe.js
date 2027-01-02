// 大图层左右滑动的判定(纯函数,ImageLightbox.jsx 只负责接事件和摆位置)。

// 按下之后横着走过这么远才算滑动;没到之前松手仍是普通点击。
export const SWIPE_START_DISTANCE = 8;
// 两张图之间的距离。要比大图层四周的留白宽,旁边那张平时才不会露出来。
export const SLIDE_GAP = 72;
export const SLIDE_MS = 200;

const COMMIT_RATIO = 0.18;
const FLICK_SPEED = 0.5; // 像素 / 毫秒
const FLICK_DISTANCE = 24;
const EDGE_RESISTANCE = 0.25;

// 'pending' 还看不出方向;'swipe' 横着滑;'ignore' 竖着走,这一次不归我们管。
export function swipeIntent(dx, dy) {
  if (Math.hypot(dx, dy) < SWIPE_START_DISTANCE) return 'pending';
  return Math.abs(dx) > Math.abs(dy) ? 'swipe' : 'ignore';
}

// 图片跟手走多远。那一边没有图了就拉不动。
export function swipeOffset(dx, { canPrevious, canNext }) {
  const blocked = dx > 0 ? !canPrevious : !canNext;
  return blocked ? dx * EDGE_RESISTANCE : dx;
}

// 松手时换哪一张:-1 上一张,1 下一张,0 弹回去。拖得够远或甩得够快才换。
export function swipeStep(dx, { width, speed = 0, canPrevious, canNext }) {
  const far = Math.abs(dx) >= Math.max(1, width) * COMMIT_RATIO;
  const flicked = Math.abs(dx) >= FLICK_DISTANCE && Math.abs(speed) >= FLICK_SPEED && Math.sign(speed) === Math.sign(dx);
  if (!far && !flicked) return 0;
  if (dx > 0) return canPrevious ? -1 : 0;
  return canNext ? 1 : 0;
}

const WHEEL_STEP_DISTANCE = 40;
const WHEEL_GESTURE_GAP = 160;
const WHEEL_LINE_PIXELS = 16;

// 触控板两指横滑(横向滚轮)。一次手势带着惯性能发几百个事件,只换一张;停下来再滑才算下一次。
export function createWheelStepper() {
  let total = 0;
  let last = -Infinity;
  let spent = false;
  return ({ deltaX, deltaMode = 0, timeStamp }) => {
    if (timeStamp - last > WHEEL_GESTURE_GAP) {
      total = 0;
      spent = false;
    }
    last = timeStamp;
    if (spent) return 0;
    total += deltaMode === 0 ? deltaX : deltaX * WHEEL_LINE_PIXELS;
    if (Math.abs(total) < WHEEL_STEP_DISTANCE) return 0;
    spent = true;
    return total > 0 ? 1 : -1;
  };
}
