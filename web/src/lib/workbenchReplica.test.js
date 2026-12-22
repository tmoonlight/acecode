import assert from 'node:assert/strict';
import { createSessionWorkbench } from './sessionWorkbench.js';
import {
  applyUnit,
  changedUnits,
  compareClocks,
  createWorkbenchReplica,
} from './workbenchReplica.js';

// 两个窗口各一份工作台,中间用队列当通道:deliver() 之前消息都在路上,
// 这样才能摆出「两边同时写」的局面。
function pair() {
  const host = { store: createSessionWorkbench({}), inbox: [], sent: 0 };
  const panel = { store: createSessionWorkbench({}), inbox: [], sent: 0 };
  host.replica = createWorkbenchReplica({
    store: host.store, writer: 'host', role: 'host',
    send: (message) => { host.sent += 1; panel.inbox.push(structuredClone(message)); },
  });
  panel.replica = createWorkbenchReplica({
    store: panel.store, writer: 'panel', role: 'panel',
    send: (message) => { panel.sent += 1; host.inbox.push(structuredClone(message)); },
  });
  const deliver = (side) => {
    const batch = side.inbox.splice(0);
    for (const message of batch) side.replica.receive(message);
    return batch.length;
  };
  return { host, panel, deliver, settle() { while (deliver(host) + deliver(panel) > 0); } };
}

const OWNER = 'session:s1';
const previews = (side) => side.store.get(OWNER, 'previews', () => ({}));

// ── 单元切分 ─────────────────────────────────────────────────────────────
// 场景:页签状态里同时改了两个视图的文件页签、删掉一个视图的页签顺序、改了一个标量。
// 期望:每个「顶层键 + 子键」各出一个单元,删掉的单元值为 undefined,没变的不出现。
{
  const before = { fileTabsByView: { a: [1], b: [2] }, tabOrderByView: { a: ['x'] }, toolTabSeq: 1, kept: { k: 1 } };
  const after = { fileTabsByView: { a: [1, 3], b: before.fileTabsByView.b }, tabOrderByView: {}, toolTabSeq: 2, kept: before.kept };
  const units = changedUnits(before, after, true);
  assert.deepEqual(units.map((unit) => unit.path.join('/')).sort(), ['fileTabsByView/a', 'tabOrderByView/a', 'toolTabSeq']);
  assert.equal(units.find((unit) => unit.path[0] === 'tabOrderByView').value, undefined);
  // 不按两层切的字段整个算一个单元。
  assert.deepEqual(changedUnits(1, 2, false), [{ path: [], value: 2 }]);
  assert.deepEqual(changedUnits(before, before, true), []);
  // 套用单元:删掉子键、写入子键、写入标量。
  assert.deepEqual(applyUnit({ a: { x: 1, y: 2 } }, ['a', 'x'], undefined, true), { a: { y: 2 } });
  assert.deepEqual(applyUnit(undefined, ['a', 'x'], 5, true), { a: { x: 5 } });
  assert.deepEqual(applyUnit({ n: 1 }, ['n'], 2, true), { n: 2 });
}

// 场景:两个时钟计数相同、写入者不同。期望:两边按同一规则分出先后(否则收敛不了)。
assert.equal(compareClocks([3, 'host'], [3, 'panel']), -1);
assert.equal(compareClocks([4, 'host'], [3, 'panel']), 1);
assert.equal(compareClocks([3, 'host'], undefined), 1);

// ── 接上:主窗口把当前内容整份发给面板窗口 ───────────────────────────────
// 场景:主窗口已经开着一个文件页签,文件树展开过目录,这时面板窗口接上。
// 期望:面板窗口拿到页签;只带一次的字段(文件树展开)也带过去;不该出窗口的字段不带。
{
  const { host, panel } = pair();
  host.store.set(OWNER, 'previews', { fileTabsByView: { v: [{ key: 'f1' }] }, activeTabByView: { v: 'f1' } });
  host.store.set(OWNER, 'expandedDirs', new Map([['cwd', new Set(['src'])]]));
  host.store.set(OWNER, 'previewHidden', true);
  host.store.set(OWNER, 'consoleDock', { open: true });
  host.replica.setOwner(OWNER);
  const snapshot = structuredClone(host.replica.snapshot());
  panel.replica.receive(snapshot);
  panel.replica.setOwner(OWNER);
  assert.deepEqual(previews(panel), previews(host));
  assert.deepEqual(panel.store.get(OWNER, 'expandedDirs'), new Map([['cwd', new Set(['src'])]]));
  assert.equal(panel.store.has(OWNER, 'previewHidden'), false, '面板是否隐藏是各窗口自己的事');
  assert.equal(panel.store.has(OWNER, 'consoleDock'), false);
}

// ── 来回同步,不回弹 ─────────────────────────────────────────────────────
// 场景:面板窗口里激活了另一个页签,随后主窗口里打开一个新文件。
// 期望:两边状态一致;收到对面的写入后不再原样发回去(否则两个窗口互相弹个不停)。
{
  const { host, panel, deliver, settle } = pair();
  host.store.set(OWNER, 'previews', { fileTabsByView: { v: [{ key: 'f1' }, { key: 'f2' }] }, activeTabByView: { v: 'f1' } });
  host.replica.setOwner(OWNER);
  panel.replica.receive(structuredClone(host.replica.snapshot()));
  panel.replica.setOwner(OWNER);

  panel.store.set(OWNER, 'previews', (state) => ({ ...state, activeTabByView: { v: 'f2' } }));
  assert.equal(panel.sent, 1);
  assert.equal(deliver(host), 1);
  assert.equal(previews(host).activeTabByView.v, 'f2');
  assert.equal(host.sent, 0, '收到的写入不能再发回去');

  host.store.set(OWNER, 'previews', (state) => ({
    ...state,
    fileTabsByView: { v: [...state.fileTabsByView.v, { key: 'f3' }] },
    activeTabByView: { v: 'f3' },
  }));
  settle();
  assert.deepEqual(previews(panel), previews(host));
  assert.equal(previews(panel).fileTabsByView.v.length, 3);
  assert.equal(panel.sent, 1);
}

// ── 两边同时写不同的单元:都留下 ─────────────────────────────────────────
// 触发场景(这套切分要防的问题):用户在面板窗口里给文件打字(未保存的修改存在文件页签
// 那个单元里),同一瞬间主窗口因为智能体在浏览网页而更新了页签顺序。
// 期望:两个写入都保留。整份状态后写的赢的话,打的字会被主窗口的旧副本盖掉。
{
  const { host, panel, settle } = pair();
  host.store.set(OWNER, 'previews', {
    fileTabsByView: { v: [{ key: 'f1', edit: { baselineText: 'a', text: 'a' } }] },
    tabOrderByView: { v: ['f1'] },
  });
  host.replica.setOwner(OWNER);
  panel.replica.receive(structuredClone(host.replica.snapshot()));
  panel.replica.setOwner(OWNER);

  panel.store.set(OWNER, 'previews', (state) => ({
    ...state, fileTabsByView: { v: [{ key: 'f1', edit: { baselineText: 'a', text: 'ab' } }] },
  }));
  host.store.set(OWNER, 'previews', (state) => ({ ...state, tabOrderByView: { v: ['f1', 'browser:1'] } }));
  settle();
  assert.equal(previews(host).fileTabsByView.v[0].edit.text, 'ab');
  assert.equal(previews(panel).fileTabsByView.v[0].edit.text, 'ab');
  assert.deepEqual(previews(panel).tabOrderByView.v, ['f1', 'browser:1']);
  assert.deepEqual(previews(host), previews(panel));
}

// ── 两边同时写同一个单元:收敛到同一份 ───────────────────────────────────
// 场景:两个窗口在消息还在路上时各自改了「当前页签」。
// 期望:谁赢无所谓,但两边最后必须一样。
{
  const { host, panel, settle } = pair();
  host.store.set(OWNER, 'previews', { activeTabByView: { v: 'f1' } });
  host.replica.setOwner(OWNER);
  panel.replica.receive(structuredClone(host.replica.snapshot()));
  panel.replica.setOwner(OWNER);
  host.store.set(OWNER, 'previews', (state) => ({ ...state, activeTabByView: { v: 'from-host' } }));
  panel.store.set(OWNER, 'previews', (state) => ({ ...state, activeTabByView: { v: 'from-panel' } }));
  settle();
  assert.equal(previews(host).activeTabByView.v, previews(panel).activeTabByView.v);
}

// ── 面板窗口不能替主窗口决定浏览器 / 模拟器页签 ──────────────────────────
// 触发场景:面板窗口里没有内嵌浏览器,它的页面按「一个浏览器页都没有」对账,会把
// 浏览器页签从自己的副本里清掉。
// 期望:这次清理不发给主窗口;即使有人伪造这样的消息,主窗口也不收。
{
  const { host, panel, settle } = pair();
  host.store.set(OWNER, 'previews', {
    browserTabsBySession: { s1: [{ key: 'browser:1' }] },
    simulatorTabsBySession: { s1: [{ key: 'sim:1' }] },
    fileTabsByView: { v: [] },
  });
  host.replica.setOwner(OWNER);
  panel.replica.receive(structuredClone(host.replica.snapshot()));
  panel.replica.setOwner(OWNER);
  assert.equal(previews(panel).browserTabsBySession.s1.length, 1, '面板窗口能看到主窗口的浏览器页签记录');

  panel.store.set(OWNER, 'previews', (state) => ({ ...state, browserTabsBySession: {}, simulatorTabsBySession: {} }));
  assert.equal(panel.sent, 0);
  settle();
  assert.equal(previews(host).browserTabsBySession.s1.length, 1);

  host.replica.receive({
    owner: OWNER, time: 99,
    units: [{ field: 'previews', path: ['browserTabsBySession', 's1'], value: undefined, clock: [99, 'panel'] }],
  });
  assert.equal(previews(host).browserTabsBySession.s1.length, 1);
}

// 触发场景:浏览器页签跟着面板去了面板窗口,用户在那边开了一个新浏览器页、又关掉一个。
// 面板窗口先改自己的副本(界面立刻有反应),原生页面随后开好 / 关掉,主窗口按原生页面
// 列表对账写下新记录。
// 期望:面板窗口自己的改动不发出去;主窗口对账后的记录同步过来盖掉面板窗口的副本,两边
// 收敛到同一份;同一次写入里的「当前页签」照常同步。
{
  const { host, panel, settle } = pair();
  host.store.set(OWNER, 'previews', {
    browserTabsBySession: { s1: [{ key: 'browser:1' }, { key: 'browser:2' }] },
    activeTabByView: { v: 'browser:1' },
  });
  host.replica.setOwner(OWNER);
  panel.replica.receive(structuredClone(host.replica.snapshot()));
  panel.replica.setOwner(OWNER);

  panel.store.set(OWNER, 'previews', (state) => ({
    ...state,
    browserTabsBySession: { s1: [{ key: 'browser:1' }, { key: 'browser:3', title: '新标签页' }] },
    activeTabByView: { v: 'browser:3' },
  }));
  settle();
  assert.deepEqual(previews(host).browserTabsBySession.s1.map((tab) => tab.key), ['browser:1', 'browser:2']);
  assert.equal(previews(host).activeTabByView.v, 'browser:3', '当前页签不是只由主窗口写的部分');

  host.store.set(OWNER, 'previews', (state) => ({
    ...state,
    browserTabsBySession: { s1: [{ key: 'browser:1' }, { key: 'browser:3', title: 'Example' }] },
  }));
  settle();
  assert.deepEqual(previews(panel).browserTabsBySession, previews(host).browserTabsBySession);
  assert.equal(previews(panel).browserTabsBySession.s1[1].title, 'Example');
}

// ── 其它同步字段、别的会话、没接上时 ─────────────────────────────────────
// 场景:主窗口请求在文件树里定位一个文件(fileLocate)、改了 Git 比较基线;另外写了别的
// 会话的状态和一个不同步的字段。
// 期望:前两者到达面板窗口;后两者不发。暂停(setOwner(''))后什么都不发。
{
  const { host, panel, settle } = pair();
  host.replica.setOwner(OWNER);
  panel.replica.setOwner(OWNER);
  host.store.set(OWNER, 'fileLocate', { path: 'src/a.js', token: 1 });
  host.store.set(OWNER, 'gitBase:/repo', 'origin/main');
  host.store.set('session:other', 'fileLocate', { path: 'x', token: 9 });
  host.store.set(OWNER, 'panels', { collapsed: true });
  assert.equal(host.sent, 2);
  settle();
  assert.deepEqual(panel.store.get(OWNER, 'fileLocate'), { path: 'src/a.js', token: 1 });
  assert.equal(panel.store.get(OWNER, 'gitBase:/repo'), 'origin/main');
  assert.equal(panel.store.has('session:other', 'fileLocate'), false);
  // 输入框里带批注的引用只在主窗口有,要带过去才能在面板窗口的预览里画编号。
  host.store.set(OWNER, 'pinnedSelections', [{ id: 'q1' }], []);
  settle();
  assert.deepEqual(panel.store.get(OWNER, 'pinnedSelections'), [{ id: 'q1' }]);
  host.replica.setOwner('');
  host.store.set(OWNER, 'fileLocate', { path: 'src/b.js', token: 2 });
  assert.equal(host.sent, 3);
}

// ── 主页面重载后重新接上 ─────────────────────────────────────────────────
// 触发场景:主页面重载,时钟从 0 重新数;面板窗口那边的时钟已经数到很大。
// 期望:主窗口先跟上面板窗口的时钟(每条消息都带着),它重新发的内容和之后的写入才不会
// 被面板窗口当成旧消息丢掉。
{
  const { host, panel, settle } = pair();
  host.replica.setOwner(OWNER);
  panel.replica.setOwner(OWNER);
  for (let i = 0; i < 5; i += 1) panel.store.set(OWNER, 'reviewRequest', i + 1);
  settle();
  assert.equal(host.store.get(OWNER, 'reviewRequest'), 5);

  const reloaded = createWorkbenchReplica({
    store: host.store, writer: 'host-reloaded', role: 'host',
    send: (message) => panel.inbox.push(structuredClone(message)),
  });
  reloaded.setOwner(OWNER);
  reloaded.observeTime(panel.replica.time());
  host.store.set(OWNER, 'reviewRequest', 42);
  settle();
  assert.equal(panel.store.get(OWNER, 'reviewRequest'), 42);
  reloaded.dispose();
}
