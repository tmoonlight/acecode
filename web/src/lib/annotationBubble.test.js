import assert from 'node:assert/strict';
import test from 'node:test';
import { ANNOTATION_BUBBLE_PATH, annotationBubbleAngle, firstLineArea, placeAnnotationBubble, placeAnnotationMarks } from './annotationBubble.js';

const FRAME = { width: 600, height: 400 };
// 尖角实际落在哪里:圆心往 angle 的方向走 17,角度 0 是正下方,顺时针为正。
const tip = ({ x, y, angle }) => {
  const turn = angle * Math.PI / 180;
  return [Math.round(x - 17 * Math.sin(turn)), Math.round(y + 17 * Math.cos(turn))];
};

// 场景:圆心在一块内容的上、下、左、右和斜角。期望:每个方向都转到正对着它。
test('the bubble turns towards the content', () => {
  const area = { left: 100, top: 100, width: 80, height: 20 };
  assert.match(ANNOTATION_BUBBLE_PATH, /^M0 17Q/, '不转的时候尖角朝下');
  const angle = (x, y) => (annotationBubbleAngle({ x, y }, area) + 360) % 360;
  assert.deepEqual([angle(140, 70), angle(210, 110), angle(140, 150), angle(70, 110)], [0, 90, 180, 270]);
  assert.deepEqual([angle(200, 80), angle(200, 140), angle(80, 140), angle(80, 80)], [45, 135, 225, 315]);
});

// 场景:中间、四边、四角的格子。期望:气泡整个在框里,尖角正好在格子边上。
// 回归:以前只把圆挪进框里,尖角还朝着原来的方向,看起来指着旁边的格子。
test('the tip touches the content wherever it is, and the bubble stays in the frame', () => {
  for (const left of [0, 260, 520]) {
    for (const top of [0, 190, 380]) {
      const area = { left, top, width: 80, height: 20 };
      const place = placeAnnotationBubble(area, FRAME);
      assert.ok(place.x >= 12 && place.y >= 12 && place.x <= 588 && place.y <= 388, JSON.stringify(place));
      const [x, y] = tip(place);
      const onEdge = x >= left - 1 && x <= left + 81 && y >= top - 1 && y <= top + 21;
      assert.ok(onEdge, `${left},${top}: ${JSON.stringify([place, x, y])}`);
    }
  }
});

// 场景:一处和相邻几处都有批注。期望:后放的让开先放的,仍然指着自己那一处。
test('bubbles do not cover each other', () => {
  const placed = [];
  for (const top of [100, 100, 120, 140]) placed.push(placeAnnotationBubble({ left: 200, top, width: 80, height: 20 }, FRAME, placed));
  placed.forEach((one, index) => placed.slice(index + 1).forEach((other) => {
    assert.ok(Math.hypot(one.x - other.x, one.y - other.y) >= 24, JSON.stringify(placed));
  }));
});

// 场景:内容占满整个框,边上哪里都放不下。期望:气泡仍在框里,不报错。
test('content that fills the frame still gets a bubble', () => {
  const place = placeAnnotationBubble({ left: 0, top: 0, ...FRAME }, FRAME);
  assert.deepEqual(place, { x: 588, y: 12, angle: 0 });
});

// 场景:表格里选中的几列比可见范围宽,或上半截滚出去了。期望:指着看得见的那部分,尖角不落到外面。
test('content reaching past the frame is pointed at where it is visible', () => {
  for (const area of [{ left: 400, top: 100, width: 900, height: 20 }, { left: 200, top: -300, width: 80, height: 500 }]) {
    const [x, y] = tip(placeAnnotationBubble(area, FRAME));
    assert.ok(x >= area.left - 1 && x <= FRAME.width && y >= -1 && y <= area.top + area.height + 1, JSON.stringify([x, y]));
  }
});

// 场景:三处批注,一处滚出去了,另两处是同一块。期望:滚出去的不画,同一块的两个气泡错开。
test('marks out of view are left out and bubbles do not overlap', () => {
  const area = { left: 100, top: 100, width: 80, height: 20 };
  const marks = placeAnnotationMarks([{ id: 'a', areas: [area] }, { id: 'gone', areas: [{ ...area, top: 500 }] }, { id: 'b', areas: [area] }], FRAME);
  assert.deepEqual(marks.map(({ id }) => id), ['a', 'b']);
  const [a, b] = marks.map(({ place }) => place);
  assert.ok(Math.hypot(a.x - b.x, a.y - b.y) >= 24);
});

// 场景:Word 里选中的一句折成两行,第一行有两种字体。期望:指向第一行整行,不是第二行也不是半行。
test('a passage over several lines is pointed at on its first line', () => {
  const areas = [
    { left: 200, top: 50, width: 60, height: 18 }, { left: 260, top: 48, width: 40, height: 22 }, { left: 40, top: 74, width: 90, height: 18 },
  ];
  assert.deepEqual(firstLineArea(areas), { left: 200, top: 48, width: 100, height: 22 });
});
