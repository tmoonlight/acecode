#!/usr/bin/env node
// Deepin 25 里跑桌面版的安装包:界面用 Chromium 显示,侧边栏能开网页,详情面板能拉出成独立窗口。
//
// 用法(要 root、mmdebstrap、Node 22 以上;x64 与 ARM64 都行,用本机架构):
//   sudo node tests/scripts/deepin_wayland_desktop_test.mjs --package acecode-linux-deepin-arm64.tar.gz
//     [--work 目录]  Deepin 系统和临时文件放哪里,默认 /tmp/acecode-deepin-wayland;系统已经搭好就直接用
//     [--out 目录]   截图和日志放哪里,默认 <work>/out
//
// 系统、合成器(deepin-kwin)、XWayland 和 Chromium 都来自 Deepin 官方源。分三段:
//   1. Wayland,合成器嵌在一块虚拟屏幕里:鼠标、键盘和截图都走虚拟屏幕,所以经过合成器,与真机
//      相同。嵌着时合成器只能用 QPainter,不画圆角和阴影,**不能**拿这一段的截图判断窗框。
//   2. Wayland,合成器自己带虚拟屏幕、走 OpenGL(软件模拟的显卡):看窗框。
//   3. X11 会话,走 OpenGL:看窗框,这里还要靠 DTK。
// 不在 ctest 里;ARM64 用流水线 deepin-wayland-check 跑。
import { execFileSync, spawn } from 'node:child_process';
import fs from 'node:fs';
import http from 'node:http';
import path from 'node:path';

const args = process.argv.slice(2);
const option = (name, fallback) => (args.includes(name) ? args[args.indexOf(name) + 1] : fallback);
const archive = option('--package');
if (!archive || process.getuid() !== 0) {
  console.error('usage: sudo node deepin_wayland_desktop_test.mjs --package <acecode-linux-deepin-*.tar.gz> [--work DIR] [--out DIR]');
  process.exit(64);
}
const work = path.resolve(option('--work', '/tmp/acecode-deepin-wayland'));
const out = path.resolve(option('--out', path.join(work, 'out')));
const root = path.join(work, 'deepin');
const user = { id: 1000, home: '/home/tester', runtime: '/home/tester/run' };
const screen = { display: ':171', width: 1600, height: 1000 };
const sleep = (ms) => new Promise((resolve) => setTimeout(resolve, ms));
fs.mkdirSync(work, { recursive: true });
fs.mkdirSync(out, { recursive: true });
fs.rmSync(path.join(out, 'failed.png'), { force: true });

// ---- 系统 ----

const packages = ['deepin-kwin-wayland', 'deepin-kwin-x11', 'xwayland', 'chromium', 'chromium-sandbox', 'dbus', 'libgl1-mesa-dri', 'libgles2',
  'libegl1', 'deepin-desktop-schemas', 'gsettings-desktop-schemas', 'dconf-gsettings-backend', 'libglib2.0-bin',
  'fonts-noto-cjk', 'libwebkit2gtk-4.0-37', 'libdtkwidget5', 'dde-qt5xcb-plugin', 'libgtk-3-0', 'libxcb-shape0',
  'xvfb', 'x11-utils', 'xdotool', 'imagemagick', 'procps'];

function buildSystem() {
  if (fs.existsSync(path.join(root, 'usr/bin/kwin_wayland')) && fs.existsSync(path.join(root, 'usr/bin/kwin_x11'))) return;
  const proxy = process.env.HTTPS_PROXY || process.env.https_proxy;
  const ca = process.env.SSL_CERT_FILE;
  execFileSync('mmdebstrap', ['--mode=root', '--variant=essential', `--include=${packages.join(',')}`,
    '--aptopt=APT::Install-Recommends "false"',
    ...(proxy ? [`--aptopt=Acquire::https::Proxy "${proxy}"`] : []),
    ...(ca ? [`--aptopt=Acquire::https::CaInfo "${ca}"`] : []),
    // 这套系统只用来测试,装好就扔,所以不另外导入 Deepin 的签名公钥。
    'crimson', root, 'deb [trusted=yes] https://community-packages.deepin.com/beige crimson main community'],
  { stdio: ['ignore', 'ignore', fs.openSync(path.join(out, 'system.log'), 'w')] });
}

function stopLeftovers() {
  // 后台服务自成一组,只结束进程组会漏掉它,留到下一次运行里捣乱。
  for (const pid of fs.readdirSync('/proc').filter((name) => /^\d+$/.test(name))) {
    try {
      if (fs.readFileSync(`/proc/${pid}/environ`, 'utf8').split('\0').includes(`HOME=${user.home}`)
        && fs.readlinkSync(`/proc/${pid}/root`) === root) process.kill(Number(pid), 'SIGKILL');
    } catch { /* 已经退出 */ }
  }
}

function prepareSystem() {
  stopLeftovers();
  // 复制出来的文件不带 cap_sys_resource,容器里才能执行;合成器认自己的文件名,不能改名。
  fs.mkdirSync(path.join(root, 'opt/kwin'), { recursive: true });
  fs.copyFileSync(path.join(root, 'usr/bin/kwin_wayland'), path.join(root, 'opt/kwin/kwin_wayland'));
  fs.chmodSync(path.join(root, 'opt/kwin/kwin_wayland'), 0o755);
  fs.rmSync(path.join(root, user.home), { recursive: true, force: true, maxRetries: 10, retryDelay: 200 });
  const accounts = path.join(root, 'etc/passwd');
  if (!/^tester:/m.test(fs.readFileSync(accounts, 'utf8'))) {
    fs.appendFileSync(accounts, `tester:x:${user.id}:${user.id}::${user.home}:/bin/bash\n`);
    fs.appendFileSync(path.join(root, 'etc/group'), `tester:x:${user.id}:\n`);
  }
  write('.acecode/config.json', JSON.stringify({ provider: 'openai',
    openai: { base_url: 'http://127.0.0.1:9/v1', api_key: 'x', model: 'm' }, upgrade: { auto_update: false } }));
  fs.mkdirSync(path.join(root, user.runtime), { mode: 0o700, recursive: true });
  fs.mkdirSync(path.join(root, user.home, 'app'));
  execFileSync('tar', ['xzf', path.resolve(archive), '-C', path.join(root, user.home, 'app'), '--strip-components=1']);
  execFileSync('chown', ['-R', `${user.id}:${user.id}`, path.join(root, user.home)]);
  fs.mkdirSync(path.join(root, 'tmp/.X11-unix'), { recursive: true });
  fs.chmodSync(path.join(root, 'tmp/.X11-unix'), 0o1777);
  fs.chmodSync(path.join(root, 'tmp'), 0o1777);
  execFileSync('chroot', [root, 'glib-compile-schemas', '/usr/share/glib-2.0/schemas'], { stdio: 'ignore' });
  for (const [target, mount] of [['proc', ['-t', 'proc', 'proc']], ['dev', ['--rbind', '/dev']]]) {
    execFileSync('mount', [...mount, path.join(root, target)]);
    mounted.unshift(path.join(root, target));
  }
}

// 写到测试用户的主目录里,连同新建的目录都归这个用户:.config 写不进去时 Chromium 起不来。
function write(name, content) {
  const home = path.join(root, user.home);
  const file = path.join(home, name);
  fs.mkdirSync(path.dirname(file), { recursive: true });
  fs.writeFileSync(file, content);
  for (let item = file; item.startsWith(home); item = path.dirname(item)) fs.chownSync(item, user.id, user.id);
}

// ---- 在系统里执行 ----

const mounted = [];
const children = [];
const session = { DISPLAY: screen.display };
const command = (env, argv) => ['--userspec', `${user.id}:${user.id}`, root, 'env', '-i', 'PATH=/usr/bin:/bin',
  `HOME=${user.home}`, 'USER=tester', 'LANG=C.UTF-8', `XDG_RUNTIME_DIR=${user.runtime}`,
  ...Object.entries(env).map(([key, value]) => `${key}=${value}`), ...argv];

function start(name, env, argv) {
  const log = fs.openSync(path.join(out, `${name}.log`), 'w');
  const child = spawn('chroot', command(env, argv), { stdio: ['ignore', log, log], detached: true });
  children.unshift(child);
  return child;
}

function run(env, ...argv) {
  try {
    return execFileSync('chroot', command(env, argv), { encoding: 'utf8', stdio: ['ignore', 'pipe', 'ignore'], timeout: 15000 }).trim();
  } catch { return ''; }
}

async function until(condition, what, ms = 30000) {
  for (const started = Date.now(); Date.now() - started < ms; await sleep(100)) {
    try { const value = await condition(); if (value) return value; } catch { /* 还没好 */ }
  }
  throw new Error(`timed out: ${what}`);
}

async function startScreen() {
  start('screen', {}, ['Xvfb', screen.display, '-screen', '0', `${screen.width}x${screen.height}x24`]);
  await until(() => run({ DISPLAY: screen.display }, 'xdpyinfo'), 'the virtual screen');
}

// kind:nested(嵌在虚拟屏幕里的 Wayland)、wayland(走 OpenGL)、x11(走 OpenGL)。
async function startSession(kind) {
  const told = path.join(root, user.home, 'session');
  fs.rmSync(told, { force: true });
  // 应用与合成器用同一条会话总线,和真机一样。
  const tell = 'echo "$DISPLAY ${WAYLAND_DISPLAY:--} $DBUS_SESSION_BUS_ADDRESS $XAUTHORITY" > $HOME/session';
  write('tell.sh', `#!/bin/sh\n${tell}\nexec sleep infinity\n`);
  write('x11.sh', `#!/bin/sh\n${tell}\nexec kwin_x11 --replace\n`);
  for (const name of ['tell.sh', 'x11.sh']) fs.chmodSync(path.join(root, user.home, name), 0o755);
  // 这几个特效默认显卡上下文一直有效,嵌在别的屏幕里时不成立,一触发合成器就退出(任何程序最大化都会)。
  // scissor 画圆角,走 OpenGL 时要留着。
  const effects = ['alttabthumbnaillist', 'maximizeex', 'multitaskview', 'outputlocator', 'splitscreen', ...(kind === 'nested' ? ['scissor'] : [])];
  // 窗框插件在真机上由桌面的默认配置指定。
  const settings = `[org.kde.kdecoration2]\nlibrary=com.deepin.chameleon\n[Plugins]\n${effects.map((name) => `${name}Enabled=false\n`).join('')}`;
  for (const name of ['kwinrc', 'deepinwmrc']) write(`.config/${name}`, settings);
  const software = { LIBGL_ALWAYS_SOFTWARE: 1, KWIN_SCREENSHOT_NO_PERMISSION_CHECKS: 1, XDG_CURRENT_DESKTOP: 'DDE' };
  if (kind !== 'wayland') await startScreen();
  if (kind === 'x11') {
    start(`compositor-${kind}`, { ...software, DISPLAY: screen.display, KWIN_COMPOSE: 'O2', XDG_SESSION_TYPE: 'x11' },
      ['dbus-run-session', '--', `${user.home}/x11.sh`]);
    await until(() => run({ DISPLAY: screen.display }, 'xprop', '-root', '_NET_SUPPORTED').includes('_DEEPIN_NO_TITLEBAR'), 'the window manager');
  } else {
    start(`compositor-${kind}`, { ...software, DISPLAY: screen.display, KWIN_COMPOSE: 'O2ES', XDG_SESSION_TYPE: 'wayland' },
      ['dbus-run-session', '--', '/opt/kwin/kwin_wayland', ...(kind === 'nested' ? ['--x11-display', screen.display] : ['--virtual']),
        '--width', screen.width, '--height', screen.height, '--no-lockscreen', '--xwayland', '--socket', 'wayland-0', `${user.home}/tell.sh`]);
  }
  const values = await until(() => fs.readFileSync(told, 'utf8').trim(), 'the compositor');
  const [display, wayland, bus, authority] = values.split(' ');
  for (const key of Object.keys(session)) delete session[key];
  Object.assign(session, { DISPLAY: display, XDG_SESSION_TYPE: kind === 'x11' ? 'x11' : 'wayland', XDG_CURRENT_DESKTOP: 'DDE',
    DBUS_SESSION_BUS_ADDRESS: bus, ...(wayland === '-' ? {} : { WAYLAND_DISPLAY: wayland }), ...(authority ? { XAUTHORITY: authority } : {}) });
}

async function stopSession() {
  for (const child of children.splice(0)) { try { process.kill(-child.pid, 'SIGKILL'); } catch { /* 已经退出 */ } }
  stopLeftovers();
  await sleep(500);
}

// ---- 操作界面 ----

const input = (...argv) => run({ DISPLAY: screen.display }, 'xdotool', ...argv);
const windows = () => (run(session, 'xprop', '-root', '_NET_CLIENT_LIST').match(/0x[0-9a-f]+/g) || [])
  .filter((id) => /acecode/i.test(run(session, 'xprop', '-id', id, 'WM_CLASS')) && !/SPLASH/.test(run(session, 'xprop', '-id', id, '_NET_WM_WINDOW_TYPE')));

function geometry(id = windows()[0]) {
  const info = run(session, 'xwininfo', '-id', id);
  const number = (key) => Number(info.match(new RegExp(`${key}:\\s+(-?\\d+)`))[1]);
  return { x: number('Absolute upper-left X'), y: number('Absolute upper-left Y'), width: number('Width'), height: number('Height') };
}

// 合成器画出来的样子(没有嵌在虚拟屏幕里时,画面只有它自己有)。
function compositorScreenshot(name) {
  const reply = run(session, 'gdbus', 'call', '--session', '--dest', 'org.kde.KWin', '--object-path', '/Screenshot',
    '--method', 'org.kde.kwin.Screenshot.screenshotFullscreen', 'false');
  const source = reply.match(/\/[^']+\.(?:png|jpg)/)?.[0];
  if (!source) throw new Error(`no picture from the compositor: ${reply}`);
  const file = `${user.home}/${name}.png`;
  run({}, 'convert', source, file);
  fs.copyFileSync(path.join(root, file), path.join(out, `${name}.png`));
  return file;
}

function screenshot(name) {
  const file = `${user.home}/${name}.png`;
  run({ DISPLAY: screen.display }, 'import', '-window', 'root', file);
  fs.copyFileSync(path.join(root, file), path.join(out, `${name}.png`));
  return file;
}

const pixel = (file, x, y) => run({}, 'convert', file, '-format', `%[hex:u.p{${x},${y}}]`, 'info:').slice(0, 6).toLowerCase();
const click = async (x, y) => {
  input('mousemove', Math.round(x) - 4, Math.round(y));
  await sleep(60);
  input('mousemove', Math.round(x), Math.round(y));
  await sleep(120);
  input('click', 1);
  await sleep(300);
};

function debuggingPort() {
  const base = path.join(root, user.home, '.local/share/acecode/webview');
  for (const name of fs.readdirSync(base, { recursive: true })) {
    if (name.endsWith('DevToolsActivePort')) return fs.readFileSync(path.join(base, name), 'utf8').split('\n')[0];
  }
  return '';
}

// 只用来读页面和找元素的位置;点击和打字一律走虚拟屏幕。
async function evaluate(matches, expression) {
  const targets = await (await fetch(`http://127.0.0.1:${debuggingPort()}/json/list`)).json();
  const target = targets.find((item) => item.type === 'page' && matches(item.url));
  if (!target) throw new Error(`no such page: ${targets.map((item) => item.url).join()}`);
  const socket = new WebSocket(target.webSocketDebuggerUrl);
  await new Promise((resolve, reject) => { socket.onopen = resolve; socket.onerror = reject; });
  const reply = await new Promise((resolve) => {
    socket.onmessage = (message) => resolve(JSON.parse(message.data));
    socket.send(JSON.stringify({ id: 1, method: 'Runtime.evaluate',
      params: { expression: `(async () => (${expression}))()`, awaitPromise: true, returnByValue: true } }));
    setTimeout(() => resolve({}), 8000);
  });
  socket.close();
  return reply.result?.result?.value;
}

const startApp = (name) => start(name, { ...session, WEBVIEW_CHROMIUM_ARGUMENTS: '--remote-debugging-port=0' }, [`${user.home}/app/acecode-desktop`]);
const isPanel = (url) => url.includes('ace_panel=');

const results = [];
const check = (name, passed, detail = '') => {
  results.push(passed);
  console.log(`${passed ? 'PASS' : 'FAIL'} ${name}${detail === '' ? '' : `  (${detail})`}`);
};

// 模型服务:什么都答一句,有了会话才能把详情面板拉出去。
function answer(request, response) {
  let body = '';
  request.on('data', (chunk) => { body += chunk; });
  request.on('end', () => {
    const message = { role: 'assistant', content: 'fixture answer' };
    const reply = (choice) => JSON.stringify({ id: 'x', model: 'm', choices: [{ index: 0, ...choice }] });
    if (!JSON.parse(body).stream) return response.end(reply({ message, finish_reason: 'stop' }));
    response.setHeader('content-type', 'text/event-stream');
    return response.end(`data: ${reply({ delta: message, finish_reason: null })}\n\ndata: ${reply({ delta: {}, finish_reason: 'stop' })}\n\ndata: [DONE]\n\n`);
  });
}

async function main() {
  const site = http.createServer((request, response) => (request.method === 'POST' ? answer(request, response) : response.end(`<!doctype html><title>${request.url.slice(1)}</title>
    <body style="margin:0;background:#cde7d0"><button onclick="document.title='clicked '+event.isTrusted"
    style="margin:40px 20px">button</button><input></body>`)));
  await new Promise((resolve) => site.listen(0, '127.0.0.1', resolve));
  const origin = `http://127.0.0.1:${site.address().port}`;
  write('.acecode/config.json', JSON.stringify({ provider: 'openai',
    openai: { base_url: `${origin}/v1`, api_key: 'x', model: 'm' }, upgrade: { auto_update: false } }));
  const ours = (url) => /^http:\/\/127\.0\.0\.1/.test(url) && !url.startsWith(origin);
  const ui = (expression) => evaluate((url) => ours(url) && !isPanel(url), expression);
  const panel = (expression) => evaluate((url) => ours(url) && isPanel(url), expression);
  const page = (expression) => evaluate((url) => url.startsWith(origin), expression);
  // 元素中心在屏幕上的位置。测试用的浏览器在页面上方可能有提示条,用内外高度差减掉。
  // where 是元素所在的页面,id 是那个页面的窗口。
  const center = async (selector, where = ui, id = windows()[0]) => {
    const spot = await where(`(() => { const box = (${selector}).getBoundingClientRect();
      return { x: box.x + box.width / 2, y: box.y + box.height / 2 + outerHeight - innerHeight, scale: devicePixelRatio }; })()`);
    const frame = geometry(id);
    return [frame.x + spot.x * spot.scale, frame.y + spot.y * spot.scale];
  };
  const button = (label) => `[...document.querySelectorAll('button')].find((item) => item.offsetParent
    && (item.getAttribute('aria-label') || item.title || '').includes('${label}'))`;
  const viewport = "document.querySelector('.ace-agent-browser-native-viewport')";
  const inPage = async (selector, where = ui, id = windows()[0]) => {
    const area = await where(`(() => { const box = ${viewport}.getBoundingClientRect();
      return { x: box.x, y: box.y + outerHeight - innerHeight, scale: devicePixelRatio }; })()`);
    const spot = await page(`(() => { const box = document.querySelector('${selector}').getBoundingClientRect();
      return { x: box.x + box.width / 2, y: box.y + box.height / 2 + outerHeight - innerHeight }; })()`);
    const frame = geometry(id);
    return [frame.x + (area.x + spot.x) * area.scale, frame.y + (area.y + spot.y) * area.scale];
  };

  check('the session is Wayland with XWayland', /XWAYLAND/.test(run(session, 'xdpyinfo')), `${session.WAYLAND_DISPLAY} ${session.DISPLAY}`);
  const app = startApp('desktop');
  await until(() => windows().length, 'the window', 60000);
  await until(() => ui("!!document.querySelector('[contenteditable=true]')"), 'the interface', 60000);
  await sleep(3000);
  const version = await ui("navigator.userAgent.match(/Chrome\\/(\\d+)/)?.[1]");
  check('Chromium shows the interface', Number(version) >= 111, `Chromium ${version}, ${run({}, 'uname', '-m')}`);
  const home = screenshot('1-home');
  const colors = Number(run({}, 'convert', home, '-format', '%k', 'info:'));
  check('the window is painted', colors > 500, `${colors} colors`);

  await click(...await center("document.querySelector('[contenteditable=true]')"));
  input('type', '--delay', '30', 'hello deepin');
  await sleep(500);
  const typed = await ui("document.querySelector('[contenteditable=true]').innerText");
  check('typing in the composer', typed.includes('hello deepin'), typed);

  input('key', 'Return');
  await until(() => ui("document.body.innerText.includes('fixture answer')"), 'the conversation');
  await sleep(1000);

  await click(...await center(button('打开浏览器')));
  await until(() => ui("!!document.querySelector('input.ace-agent-browser-address')"), 'the sidebar browser');
  await sleep(1500);
  await click(...await center("document.querySelector('input.ace-agent-browser-address')"));
  input('key', 'ctrl+a');
  input('type', '--delay', '10', `${origin}/first`);
  input('key', 'Return');
  await until(() => page("document.title === 'first'"), 'the web page');
  await sleep(1500);
  const [x, y] = await inPage('button');
  const shown = screenshot('2-sidebar');
  check('the web page is on screen', pixel(shown, Math.round(x), Math.round(y) - 30) === 'cde7d0', pixel(shown, Math.round(x), Math.round(y) - 30));
  await click(x, y);
  check('a click reaches the web page', await page('document.title') === 'clicked true', await page('document.title'));
  await click(...await inPage('input'));
  input('type', '--delay', '30', 'typed here');
  await sleep(400);
  const value = await page("document.querySelector('input').value");
  check('typing in the web page', value === 'typed here', value);

  await click(...await center(button('在新窗口中打开')));
  const pulled = await until(() => windows().length === 2 && windows()[1], 'the panel in its own window');
  await until(() => panel(`!!${viewport}`), 'the web page in the panel window');
  await sleep(1500);
  const [px, py] = await inPage('button', panel, pulled);
  const separate = screenshot('3-panel');
  check('the panel window shows the web page', pixel(separate, Math.round(px), Math.round(py) - 30) === 'cde7d0', pixel(separate, Math.round(px), Math.round(py) - 30));
  await click(...await inPage('input', panel, pulled));
  input('type', '--delay', '30', ' again');
  await sleep(400);
  const more = await page("document.querySelector('input').value");
  check('typing in the panel window', more === 'typed here again', more);
  check('the page draws an outline when the system draws none', await panel('window.__ACECODE_PANEL_WINDOW_OUTLINE__ === true'));
  const from = geometry(pulled);
  const [gx, gy] = await center("document.querySelector('.ace-preview-details-drag-gap')", panel, pulled);
  input('mousemove', Math.round(gx) - 4, Math.round(gy));
  await sleep(100);
  input('mousemove', Math.round(gx), Math.round(gy));
  await sleep(200);
  input('mousedown', 1);
  for (let step = 1; step <= 10; step += 1) {
    input('mousemove', Math.round(gx) + step * 8, Math.round(gy) + step * 5);
    await sleep(40);
  }
  input('mouseup', 1);
  await sleep(800);
  const to = geometry(pulled);
  check('dragging the panel window', Math.abs(to.x - from.x - 80) < 20 && Math.abs(to.y - from.y - 50) < 20, `${to.x - from.x},${to.y - from.y}`);
  await click(...await center(button('放回主窗口'), panel, pulled));
  await until(() => windows().length === 1, 'the panel to go back');
  await until(() => ui(`!!${viewport}`), 'the web page in the main window');
  await sleep(1000);
  await page("document.title = 'back'");
  await click(...await inPage('button'));
  check('the web page is back in the main window', await page('document.title') === 'clicked true', await page('document.title'));

  const before = geometry();
  await click(...await center("document.querySelectorAll('.ace-window-control')[1]"));
  await sleep(1500);
  const large = geometry();
  const fits = async () => page('innerWidth').then(async (width) => Math.abs(width - await ui("Math.round(document.querySelector('.ace-agent-browser-native-viewport').getBoundingClientRect().width)")) <= 1);
  check('maximize', large.width === screen.width && await fits(), `${large.width}x${large.height}`);
  screenshot('4-maximized');
  await click(...await center("document.querySelectorAll('.ace-window-control')[1]"));
  await sleep(1500);
  check('restore', geometry().width === before.width && await fits(), `${geometry().width}x${geometry().height}`);

  await click(...await center("document.querySelectorAll('.ace-window-control')[2]"));
  await until(() => app.exitCode !== null, 'the app to quit', 20000).then(() => check('the close button quits', true),
    (error) => check('the close button quits', false, error.message));
  site.close();
}

// 走 OpenGL 的会话里,合成器要给主窗口和面板窗口都画上圆角和阴影。接着上一段留下的会话往下走。
async function frames(kind) {
  await startSession(kind);
  const compositing = run(session, 'gdbus', 'call', '--session', '--dest', 'org.kde.KWin', '--object-path', '/Compositor',
    '--method', 'org.freedesktop.DBus.Properties.Get', 'org.kde.kwin.Compositing', 'compositingType');
  check(`${kind}: the compositor uses OpenGL`, compositing.includes('gl'), compositing);
  const app = startApp(`desktop-${kind}`);
  const ui = (expression) => evaluate((url) => /^http:\/\/127\.0\.0\.1/.test(url) && !isPanel(url), expression);
  const button = (label) => `[...document.querySelectorAll('button')].find((item) => item.offsetParent
    && (item.getAttribute('aria-label') || item.title || '').includes('${label}'))`;
  await until(() => ui("document.body.innerText.includes('fixture answer')"), 'the last conversation', 60000);
  await sleep(2000);
  if (!await ui(`!!${button('在新窗口中打开')}`)) await ui(`${button('右侧面板')}.click()`);
  await until(() => ui(`!!${button('在新窗口中打开')}`), 'the panel');
  await ui(`${button('在新窗口中打开')}.click()`);
  await until(() => windows().length === 2, 'the panel in its own window');
  await until(() => evaluate(isPanel, "!!document.querySelector('.ace-preview-details-tabs')"), 'the page in the panel window');
  await sleep(2500);
  const picture = kind === 'x11' ? screenshot(`5-frames-${kind}`) : compositorScreenshot(`5-frames-${kind}`);
  const light = (x, y) => Number(run({}, 'convert', picture, '-colorspace', 'Gray', '-format', `%[fx:round(255*p{${x},${y}})]`, 'info:'));
  const [main, panel] = windows().map((id) => geometry(id));
  // 主窗口在黑色桌面上:角上露出来的是桌面。
  const corner = [light(main.x, main.y), light(main.x + 14, main.y + 3)];
  check(`${kind}: the main window has round corners`, corner[0] < 120 && corner[1] > 200, corner.join());
  // 面板窗口盖在浅色的主窗口上:右边外侧紧挨着的地方要比离远了的地方暗。
  const middle = Math.round(panel.y + panel.height / 2);
  const shadow = [3, 120].map((distance) => light(panel.x + panel.width + distance, middle));
  check(`${kind}: the panel window has a shadow`, shadow[1] > 230 && shadow[1] - shadow[0] > 20, shadow.join());
  const round = [light(panel.x, panel.y), light(panel.x + 14, panel.y + 3)];
  check(`${kind}: the panel window has round corners`, round[1] - round[0] > 8, round.join());
  check(`${kind}: no second outline`, await evaluate(isPanel, 'window.__ACECODE_PANEL_WINDOW_OUTLINE__ === undefined'));
  // 面板还开着就退出:DTK 的对象有先后顺序,放错了会在这里崩。
  await ui("void document.querySelectorAll('.ace-window-control')[2].click()");
  await until(() => app.exitCode !== null || app.signalCode !== null, 'the app to quit', 20000).catch(() => {});
  check(`${kind}: quits with the panel window open`, app.exitCode === 0, `${app.exitCode} ${app.signalCode || ''}`);
}

try {
  buildSystem();
  prepareSystem();
  await startSession('nested');
  await main();
  for (const kind of ['wayland', 'x11']) {
    await stopSession();
    await frames(kind);
  }
} catch (error) {
  check('finished', false, error.message);
  if (windows().length) screenshot('failed');
  for (const name of ['system', 'compositor-nested', 'desktop', 'compositor-wayland', 'desktop-wayland', 'compositor-x11', 'desktop-x11']) {
    const file = path.join(out, `${name}.log`);
    if (fs.existsSync(file)) console.log(`--- ${name}.log\n${fs.readFileSync(file, 'utf8').trim().split('\n').slice(-12).join('\n')}`);
  }
  // 用了哪个浏览器、为什么退回 WebKitGTK,只有 ACECode 自己的日志里有。
  const logs = path.join(root, user.home, '.acecode/logs');
  for (const name of fs.existsSync(logs) ? fs.readdirSync(logs).filter((item) => item.startsWith('desktop')) : []) {
    console.log(`--- ${name}\n${fs.readFileSync(path.join(logs, name), 'utf8').split('\n')
      .filter((line) => !/^\d\d:\d\d.* (INF|DBG) /.test(line) || line.includes('using ')).slice(-20).join('\n')}`);
  }
} finally {
  for (const child of children) { try { process.kill(-child.pid, 'SIGKILL'); } catch { /* 已经退出 */ } }
  stopLeftovers();
  await sleep(500);
  const logs = path.join(root, user.home, '.acecode/logs');
  if (fs.existsSync(logs)) fs.cpSync(logs, path.join(out, 'acecode-logs'), { recursive: true });
  for (const target of mounted) execFileSync('umount', ['-l', target]);
}
const failed = results.filter((passed) => !passed).length;
console.log(failed ? `${failed} FAILED` : 'ALL PASSED');
process.exit(failed ? 1 : 0);
