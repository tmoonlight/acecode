// 两个窗口之间复制会话工作台里的一部分状态(详情面板拉出成独立窗口时用)。
//
// 两个窗口各有一份完整的 sessionWorkbench,这里只负责把指定字段的写入搬到对面。
// 状态被切成「单元」,每个单元带一个逻辑时钟,后写的赢:两边收到的顺序不同也会收敛到
// 同一份。页签状态(previews)里还存着未保存的文件修改,所以它按两层键切开 —— 主窗口
// 更新浏览器页签标题,不会把面板窗口里正在打字的那个单元整份盖回去。

// 一直保持同步的字段。
// pinnedSelections:输入框里带批注的引用,主窗口写、面板窗口读,用来在预览里画编号(ChatView.jsx)。
export const REPLICATED_FIELDS = Object.freeze(['previews', 'reviewRequest', 'fileLocate', 'pinnedSelections']);
export const REPLICATED_FIELD_PREFIXES = Object.freeze(['gitBase:']);
// 只在接上时带过去一次、之后各管各的字段(文件树展开到哪、列表停在哪一页这类)。
export const SEEDED_FIELDS = Object.freeze(['expandedDirs', 'fileWrap', 'previewTextZoom']);
export const SEEDED_FIELD_PREFIXES = Object.freeze([
  'selectedFile:', 'markdownSource:', 'htmlSource:',
]);
// 按两层键切开的字段。
const DEEP_FIELDS = new Set(['previews']);
// 页签状态里只由主窗口写的部分:内嵌浏览器、iOS 模拟器的页签记录跟着原生页面走,由主窗口
// 按原生页面列表补齐、收掉。浏览器页签跟去面板窗口时(lib/panelWindow.js),面板窗口里
// 开页、关页会先改自己的副本让界面立刻有反应,但这些改动不发出去:原生页面开了 / 关了之后
// 主窗口对账写下的记录会同步过来,把面板窗口的副本盖掉。
export const HOST_ONLY_PREVIEW_KEYS = Object.freeze(['browserTabsBySession', 'simulatorTabsBySession']);

function isPlainObject(value) {
  return !!value && typeof value === 'object' && !Array.isArray(value)
    && !(value instanceof Map) && !(value instanceof Set);
}

function matches(field, names, prefixes) {
  return names.includes(field) || prefixes.some((prefix) => field.startsWith(prefix));
}

export function isReplicatedField(field) {
  return matches(String(field || ''), REPLICATED_FIELDS, REPLICATED_FIELD_PREFIXES);
}

export function isSeededField(field) {
  return matches(String(field || ''), SEEDED_FIELDS, SEEDED_FIELD_PREFIXES);
}

// 前后两个值之间变了的单元。path 为空表示整个字段是一个单元;value 为 undefined 表示删掉。
export function changedUnits(previous, next, deep) {
  if (!deep) return Object.is(previous, next) ? [] : [{ path: [], value: next }];
  const before = isPlainObject(previous) ? previous : {};
  const after = isPlainObject(next) ? next : {};
  const units = [];
  for (const top of new Set([...Object.keys(before), ...Object.keys(after)])) {
    if (Object.is(before[top], after[top])) continue;
    if (!isPlainObject(before[top]) && !isPlainObject(after[top])) {
      units.push({ path: [top], value: after[top] });
      continue;
    }
    const inner = isPlainObject(before[top]) ? before[top] : {};
    const innerNext = isPlainObject(after[top]) ? after[top] : {};
    for (const sub of new Set([...Object.keys(inner), ...Object.keys(innerNext)])) {
      if (!Object.is(inner[sub], innerNext[sub])) units.push({ path: [top, sub], value: innerNext[sub] });
    }
  }
  return units;
}

export function applyUnit(current, path, value, deep) {
  if (!deep || path.length === 0) return value;
  const base = isPlainObject(current) ? current : {};
  const [top, sub] = path;
  if (path.length === 1) {
    const next = { ...base };
    if (value === undefined) delete next[top];
    else next[top] = value;
    return next;
  }
  const inner = isPlainObject(base[top]) ? { ...base[top] } : {};
  if (value === undefined) delete inner[sub];
  else inner[sub] = value;
  return { ...base, [top]: inner };
}

// 时钟是 [计数, 写入者]:计数大的赢,相同时按写入者的字典序定,两边得出同一个结果。
export function compareClocks(a, b) {
  if (!a) return b ? -1 : 0;
  if (!b) return 1;
  if (a[0] !== b[0]) return a[0] < b[0] ? -1 : 1;
  if (a[1] === b[1]) return 0;
  return a[1] < b[1] ? -1 : 1;
}

// store:sessionWorkbench(observe / applyRemote / fields / has)。
// role:'host'(主窗口)或 'panel'(面板窗口)。send:把一条消息交给对面。
export function createWorkbenchReplica({ store, writer, role = 'host', send }) {
  const clocks = new Map();
  let time = 0;
  let owner = '';
  const unitKey = (unitOwner, field, path) => JSON.stringify([unitOwner, field, ...path]);
  const hostOnly = (field, path) => field === 'previews' && HOST_ONLY_PREVIEW_KEYS.includes(path[0]);

  const stopObserving = store.observe((changedOwner, field, previous, next) => {
    if (!owner || changedOwner !== owner || !isReplicatedField(field)) return;
    const units = changedUnits(previous, next, DEEP_FIELDS.has(field))
      .filter((unit) => !(role === 'panel' && hostOnly(field, unit.path)));
    if (units.length === 0) return;
    time += 1;
    const clock = [time, writer];
    send({
      owner,
      time,
      units: units.map((unit) => {
        clocks.set(unitKey(owner, field, unit.path), clock);
        return { field, path: unit.path, value: unit.value, clock };
      }),
    });
  });

  return {
    time: () => time,
    // 对面每条消息都带着它的时钟;跟上它,本窗口之后的写入才排得到它已有写入的后面。
    observeTime(remote) {
      if (Number.isFinite(remote) && remote > time) time = remote;
    },
    // 当前要同步的工作台身份;空串表示暂停(没接上,或当前页面没有可同步的内容)。
    setOwner(next) { owner = next || ''; },
    owner: () => owner,
    // 某个身份下全部要同步的内容。接上、切换会话时发给对面。
    snapshot(target = owner) {
      if (!target) return { owner: '', time, units: [], seeds: [] };
      time += 1;
      const stamp = [time, writer];
      const units = [];
      const seeds = [];
      for (const [field, value] of store.fields(target)) {
        if (isSeededField(field)) { seeds.push([field, value]); continue; }
        if (!isReplicatedField(field)) continue;
        for (const unit of changedUnits(undefined, value, DEEP_FIELDS.has(field))) {
          if (role === 'panel' && hostOnly(field, unit.path)) continue;
          const key = unitKey(target, field, unit.path);
          if (!clocks.has(key)) clocks.set(key, stamp);
          units.push({ field, path: unit.path, value: unit.value, clock: clocks.get(key) });
        }
      }
      return { owner: target, time, units, seeds };
    },
    receive(message) {
      this.observeTime(message?.time);
      const target = message?.owner;
      if (!target) return;
      for (const unit of Array.isArray(message.units) ? message.units : []) {
        const path = Array.isArray(unit?.path) ? unit.path : [];
        if (!isReplicatedField(unit?.field) || !Array.isArray(unit.clock)) continue;
        if (role === 'host' && hostOnly(unit.field, path)) continue;
        const key = unitKey(target, unit.field, path);
        if (compareClocks(unit.clock, clocks.get(key)) <= 0) continue;
        clocks.set(key, unit.clock);
        this.observeTime(unit.clock[0]);
        store.applyRemote(target, unit.field, (current) => (
          applyUnit(current, path, unit.value, DEEP_FIELDS.has(unit.field))
        ));
      }
      for (const seed of Array.isArray(message.seeds) ? message.seeds : []) {
        const [field, value] = Array.isArray(seed) ? seed : [];
        if (isSeededField(field) && !store.has(target, field)) store.applyRemote(target, field, () => value);
      }
    },
    dispose() { stopObserving(); },
  };
}
