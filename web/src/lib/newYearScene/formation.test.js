import assert from 'node:assert/strict';
import { createFormation, FORMATION_ASPECT, strokePoints, TIMELINE, writeFormation } from './formation.js';

function run(name, fn) { fn(); console.log(`[pass] ${name}`); }

let seed = 7;
const random = () => { seed = (seed * 16807) % 2147483647; return (seed - 1) / 2147483646; };
const drones = createFormation(random);
const box = { x: 500, y: 60, height: 150, width: 1600, launchX: 990, launchY: 780, launchWidth: 800 };
const at = (time, options) => {
  const output = new Float32Array(drones.length * 7);
  assert.equal(writeFormation(drones, time, box, output, 0, options), output.length);
  return drones.map((drone, i) => ({ drone, x: output[i * 7], y: output[i * 7 + 1], light: output[i * 7 + 3], red: output[i * 7 + 4], blue: output[i * 7 + 6] }));
};
const right = box.x + box.height * FORMATION_ASPECT;

// 场景:每个数字的灯点沿笔画排开。
// 期望:点都落在 100×150 的字框附近,相邻间距均匀;「7」用的灯比「6」少,多出来的几架才有返航这回事。
run('digits are evenly dotted and 7 needs fewer lights than 6', () => {
  for (const digit of ['2', '0', '6', '7']) {
    for (const { x, y } of strokePoints(digit)) assert.ok(x > -8 && x < 108 && y > -8 && y < 158, `${digit}: ${x},${y}`);
  }
  assert.ok(strokePoints('7').length < strokePoints('6').length);
  const steps = strokePoints('7').length;
  assert.equal(drones.filter((drone) => !drone.to).length, strokePoints('6').length - steps);
});

// 场景:开场的三个时刻。
// 期望:起飞前一盏都不亮;拼成 2026 时全部到位、是冷白色;变成 2027 后前三位没动、灯变成暖色,返航的几架已熄灭。
run('the formation gathers as 2026 and turns into 2027', () => {
  assert.ok(at(0).every((point) => point.light === 0));
  const gathered = at(TIMELINE.gather + 0.6);
  assert.ok(gathered.every((point) => point.light > 0.5 && point.x > box.x - 20 && point.x < right + 20 && point.y < 240));
  assert.ok(gathered.every((point) => point.blue > point.red));
  const turned = at(TIMELINE.turned + 1.5);
  assert.ok(turned.filter((point) => point.drone.to).every((point) => point.light > 0.5 && point.red > point.blue));
  assert.ok(turned.filter((point) => !point.drone.to).every((point) => point.light < 0.01));
});

// 场景:同一次启动里回到首页,不再重播开场。
// 期望:从第一帧起就是亮着的 2027,没有灯从水面升起。
run('a settled formation shows 2027 from its first frame', () => {
  const settled = at(0, { settled: true }).filter((point) => point.drone.to);
  assert.ok(settled.every((point) => point.light > 0.5 && point.red > point.blue && point.y < 240));
});
