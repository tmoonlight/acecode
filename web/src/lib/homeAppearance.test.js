import assert from 'node:assert/strict';
import {
  createHomeAppearanceImageStore,
  customHomeTitle,
  homeAppearanceImageProblem,
  homeBackgroundCssValue,
  normalizeHomeAppearanceImages,
  normalizeHomeIconShape,
  normalizeHomeIconSize,
  normalizeHomeTitleText,
  parseHomeIconSizeInput,
} from './homeAppearance.js';

async function run(name, fn) {
  try {
    await fn();
    console.log(`[pass] ${name}`);
  } catch (error) {
    console.error(`[fail] ${name}`);
    throw error;
  }
}

// 场景:设置 > 外观 > 首页「标题」输入框里粘贴了带换行 / 制表符的文字,或者写得很长。
// 期望:与 daemon 的校验同口径 —— 控制字符换成空格、去掉首尾空白、最多 100 个字符;
// 一个汉字、一个 emoji 都只算一个字符(按码点截断,不会截出半个字);不是字符串当空。
await run('首页标题文字按 daemon 同一口径清理', () => {
  assert.equal(normalizeHomeTitleText('  今天\n做点什么\t？ '), '今天 做点什么 ？');
  assert.equal(normalizeHomeTitleText('好'.repeat(120)), '好'.repeat(100));
  assert.equal(normalizeHomeTitleText('😀'.repeat(101)), '😀'.repeat(100));
  assert.equal(normalizeHomeTitleText(null), '');
  assert.equal(normalizeHomeTitleText(42), '');
});

// 场景:首页按「有没有选工作区」挑一段自定义标题。
// 期望:对应那段没填就返回 null(由首页显示内置、会翻译的文案);有工作区那段里的每个 {workspace}
// 都换成项目名;无工作区那段原样显示;用户写的 {{p0}} 这类花括号原样保留,不被当成插值。
await run('自定义首页标题按工作区挑选并替换项目名', () => {
  assert.equal(customHomeTitle({ noWorkspace: true, noWorkspaceTitle: '', workspaceTitle: '在 {workspace}' }), null);
  assert.equal(customHomeTitle({ noWorkspace: false, workspaceName: 'acecode', workspaceTitle: '' }), null);
  assert.equal(customHomeTitle({ noWorkspace: true, noWorkspaceTitle: '随便聊聊 {workspace}' }), '随便聊聊 {workspace}');
  assert.equal(
    customHomeTitle({ noWorkspace: false, workspaceName: 'acecode', workspaceTitle: '{workspace}:{workspace} 的下一步' }),
    'acecode:acecode 的下一步',
  );
  assert.equal(customHomeTitle({ noWorkspace: false, workspaceName: 'x', workspaceTitle: '{{p0}} 原样' }), '{{p0}} 原样');
});

// 场景:daemon 返回的图片状态里混进了不认识的类型、格式不对的版本号,或者旧 daemon 根本没有这个接口。
// 期望:只认 16 位小写十六进制版本号 + 四种栅格图类型,其余一律当没有(跟随主题)。
await run('图片状态只认合规的版本号与类型', () => {
  assert.deepEqual(normalizeHomeAppearanceImages(undefined), { background: null, icon: null });
  assert.deepEqual(
    normalizeHomeAppearanceImages({
      background: { version: '0123456789abcdef', type: 'image/png' },
      icon: { version: '0123456789abcdef', type: 'image/svg+xml' },
    }),
    { background: { version: '0123456789abcdef', type: 'image/png' }, icon: null },
  );
  assert.equal(normalizeHomeAppearanceImages({ background: { version: '../x', type: 'image/png' } }).background, null);
});

// 场景:设置页选了图片准备上传。
// 期望:SVG、超过上限(背景 16 MB、图标 4 MB)、空文件在前端就给出原因;合规的返回空串。
await run('上传前在前端挡掉不支持的图片', () => {
  assert.equal(homeAppearanceImageProblem({ type: 'image/png', size: 1024 }, 'icon'), '');
  assert.match(homeAppearanceImageProblem({ type: 'image/svg+xml', size: 10 }, 'icon'), /PNG/);
  assert.match(homeAppearanceImageProblem({ type: 'image/png', size: 5 * 1024 * 1024 }, 'icon'), /4 MB/);
  assert.equal(homeAppearanceImageProblem({ type: 'image/png', size: 5 * 1024 * 1024 }, 'background'), '');
  assert.match(homeAppearanceImageProblem({ type: 'image/png', size: 0 }, 'background'), /16 MB/);
});

// 场景:自定义背景图要写进首页外壳的 CSS 变量。
// 期望:只有页面自己建的 blob: 地址能进 url();http 地址、带引号或括号的值一律不用,防止拼出别的 CSS。
await run('首页背景只接受 blob 地址', () => {
  assert.equal(homeBackgroundCssValue('blob:http://127.0.0.1/abc'), 'url("blob:http://127.0.0.1/abc")');
  assert.equal(homeBackgroundCssValue('https://example.com/a.png'), null);
  assert.equal(homeBackgroundCssValue('blob:x") , url(evil'), null);
  assert.equal(homeBackgroundCssValue(''), null);
});

function fakeApi(initial) {
  const state = { ...initial };
  const reads = [];
  return {
    state,
    reads,
    getHomeAppearance: async () => ({ ...state }),
    readHomeAppearanceImage: async (kind, version) => {
      reads.push(`${kind}@${version}`);
      return { kind, version };
    },
    uploadHomeAppearanceImage: async (kind, file) => {
      state[kind] = { version: file.version, type: 'image/png' };
      return { ...state };
    },
    deleteHomeAppearanceImage: async (kind) => {
      state[kind] = null;
      return { ...state };
    },
  };
}

function urlFactory() {
  let next = 0;
  const revoked = [];
  return {
    revoked,
    createUrl: (blob) => `blob:test/${blob.kind}-${blob.version}-${++next}`,
    revoke: (url) => revoked.push(url),
  };
}

const V1 = '1111111111111111';
const V2 = '2222222222222222';

// 场景:启动时已有自定义背景;用户在设置页换了一张,再点「跟随主题」删掉。
// 期望:每个版本只取一次图;换图时拿到新图才换 URL 并释放旧 URL(首页不闪回主题背景);
// 删掉后 URL 清空并释放;图标一直没有就不去取。
await run('图片仓库按版本取图、换图后释放旧地址', async () => {
  const api = fakeApi({ background: { version: V1, type: 'image/png' }, icon: null });
  const urls = urlFactory();
  const store = createHomeAppearanceImageStore({ api, ...urls });
  let notified = 0;
  store.subscribe(() => { notified += 1; });
  store.activate();
  await store.load();
  const first = store.getSnapshot().urls.background;
  assert.match(first, /^blob:test\/background-1111/);
  assert.equal(store.getSnapshot().urls.icon, '');
  await store.load();
  assert.deepEqual(api.reads, [`background@${V1}`]);

  await store.upload('background', { version: V2 });
  assert.match(store.getSnapshot().urls.background, /^blob:test\/background-2222/);
  assert.deepEqual(urls.revoked, [first]);

  await store.remove('background');
  assert.equal(store.getSnapshot().urls.background, '');
  assert.equal(store.getSnapshot().images.background, null);
  assert.equal(urls.revoked.length, 2);
  assert.ok(notified > 0);
});

// 场景:启动时的读取很慢,用户在它回来之前已经上传了新图。
// 期望:晚到的旧状态不覆盖刚上传的新图。
await run('晚到的旧状态不盖掉刚完成的上传', async () => {
  const api = fakeApi({ background: null, icon: null });
  let releaseLoad;
  api.getHomeAppearance = () => new Promise((resolve) => { releaseLoad = () => resolve({ background: null, icon: null }); });
  const store = createHomeAppearanceImageStore({ api, ...urlFactory() });
  store.activate();
  const loading = store.load();
  await store.upload('icon', { version: V1 });
  releaseLoad();
  await loading;
  assert.equal(store.getSnapshot().images.icon?.version, V1);
  assert.match(store.getSnapshot().urls.icon, /^blob:test\/icon-1111/);
});

// 场景:图片文件在磁盘上被删了(或旧 daemon 没有取图接口),取图返回 404;旧 daemon 连状态接口也没有。
// 期望:取不到图就当没有(跟随主题),不抛错;状态接口失败时 load 也不抛错。
await run('取不到图或旧 daemon 都退回跟随主题', async () => {
  const api = fakeApi({ background: { version: V1, type: 'image/png' }, icon: null });
  api.readHomeAppearanceImage = async () => { throw new Error('HTTP 404'); };
  const store = createHomeAppearanceImageStore({ api, ...urlFactory() });
  store.activate();
  await store.load();
  assert.equal(store.getSnapshot().urls.background, '');

  const legacy = createHomeAppearanceImageStore({
    api: { getHomeAppearance: async () => { throw new Error('HTTP 404'); } },
    ...urlFactory(),
  });
  legacy.activate();
  assert.deepEqual(await legacy.load(), { background: null, icon: null });
});

// 场景:退出登录 / 换连接(或 React 开发模式下 effect 先卸再装)时仓库被停用,此时还有取图请求在路上。
// 期望:停用时释放全部 URL、状态回到空;停用前发出的请求回来后不再建新 URL;重新启用后能照常读取。
await run('停用时释放地址并作废进行中的请求', async () => {
  const api = fakeApi({ background: { version: V1, type: 'image/png' }, icon: null });
  const urls = urlFactory();
  let releaseRead;
  api.readHomeAppearanceImage = (kind, version) => new Promise((resolve) => { releaseRead = () => resolve({ kind, version }); });
  const store = createHomeAppearanceImageStore({ api, ...urls });
  store.activate();
  const loading = store.load();
  await new Promise((resolve) => setTimeout(resolve, 0));
  store.deactivate();
  releaseRead();
  await loading;
  assert.equal(store.getSnapshot().urls.background, '');
  assert.equal(store.getSnapshot().images.background, null);

  api.readHomeAppearanceImage = async (kind, version) => ({ kind, version });
  store.activate();
  await store.load();
  assert.match(store.getSnapshot().urls.background, /^blob:test\/background-1111/);
  store.deactivate();
  assert.equal(urls.revoked.length, 1);
});

// 场景:设置 > 外观 > 首页「图标」选了自己的图后可以调尺寸(24~160px)和裁切形状。
// 期望:读配置时不是范围内整数的尺寸(旧 daemon 不返回、手改成小数 / 字符串 / 越界)一律回到 48;
// 输入框里的数字四舍五入并夹到上下限,不是数字返回 null(界面恢复原值、不保存);
// 不认识的形状回到 fit(整图不裁切,即加这项设置之前的样子)。
await run('首页图标尺寸与裁切形状的取值规则', () => {
  assert.equal(normalizeHomeIconSize(undefined), 48);
  assert.equal(normalizeHomeIconSize(96), 96);
  assert.equal(normalizeHomeIconSize(24), 24);
  assert.equal(normalizeHomeIconSize(160), 160);
  for (const bad of [23, 161, 48.5, '96', null, true]) assert.equal(normalizeHomeIconSize(bad), 48);
  assert.equal(parseHomeIconSizeInput('64'), 64);
  assert.equal(parseHomeIconSizeInput(' 63.6 '), 64);
  assert.equal(parseHomeIconSizeInput('5'), 24);
  assert.equal(parseHomeIconSizeInput('999'), 160);
  for (const bad of ['', 'abc', '-10', '1e3']) assert.equal(parseHomeIconSizeInput(bad), null);
  for (const shape of ['fit', 'rect', 'rounded', 'circle']) assert.equal(normalizeHomeIconShape(shape), shape);
  for (const bad of [undefined, '', 'square', 'CIRCLE']) assert.equal(normalizeHomeIconShape(bad), 'fit');
});
