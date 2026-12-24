import assert from 'node:assert/strict';
import { readdirSync, readFileSync } from 'node:fs';
import { openFolderErrorText, openFolderSuccessText, requestOpenFolder } from './openFolder.js';

async function test(name, fn) {
  try {
    await fn();
    console.log(`[pass] ${name}`);
  } catch (error) {
    console.error(`[fail] ${name}`);
    throw error;
  }
}

const calls = [];
const client = (reply) => ({
  openInExplorer: async (path) => {
    calls.push(path);
    if (reply instanceof Error) throw reply;
    return reply;
  },
});
const httpError = (status, body) => Object.assign(new Error(`HTTP ${status}`), { status, body });

await test('桌面版走 bridge,对象和 JSON 字符串两种返回都认,不再请求接口', async () => {
  calls.length = 0;
  for (const value of [{ ok: true, path: 'C:/a' }, JSON.stringify({ ok: true, path: 'C:/a' })]) {
    const result = await requestOpenFolder('C:/a', { client: client({ ok: false }), bridge: async () => value });
    assert.deepEqual(result, { ok: true, path: 'C:/a' });
  }
  assert.deepEqual(calls, []);
});

await test('bridge 说打不开就是打不开,不重复再开一次', async () => {
  calls.length = 0;
  const result = await requestOpenFolder('C:/a', {
    client: client({ ok: true }), bridge: async () => ({ ok: false, code: 'not_found' }),
  });
  assert.equal(result.code, 'not_found');
  assert.deepEqual(calls, []);
});

await test('bridge 自己出错或返回空时改走接口', async () => {
  for (const bridge of [async () => { throw new Error('gone'); }, async () => null, async () => 'not json']) {
    calls.length = 0;
    const result = await requestOpenFolder('C:/a', { client: client({ ok: true, path: 'C:/a' }), bridge });
    assert.equal(result.ok, true);
    assert.deepEqual(calls, ['C:/a']);
  }
});

await test('接口的错误正文带回原因代号,501 归为不支持', async () => {
  const missing = await requestOpenFolder('C:/a', {
    client: client(httpError(400, { ok: false, code: 'not_found', error: 'x' })), bridge: null,
  });
  assert.deepEqual(missing, { ok: false, code: 'not_found', error: 'x' });
  const unavailable = await requestOpenFolder('C:/a', { client: client(httpError(501, { error: 'x' })), bridge: null });
  assert.equal(unavailable.code, 'unsupported');
});

await test('退到上级文件夹时要说明,不能只说已打开', () => {
  assert.equal(openFolderSuccessText({ ok: true }), '已打开文件夹');
  assert.match(openFolderSuccessText({ ok: true, fallback: 'missing' }), /已不存在.*上级文件夹/);
  assert.match(openFolderSuccessText({ ok: true, fallback: 'unsupported' }), /上级文件夹/);
});

await test('已知原因给中文说明,未知原因带上原始错误', () => {
  for (const code of ['invalid_path', 'not_found', 'unavailable', 'timeout', 'no_window']) {
    assert.doesNotMatch(openFolderErrorText({ code, error: 'english detail' }), /english/);
  }
  assert.equal(openFolderErrorText({ code: 'launch_failed', error: 'E1' }), '打开失败:E1');
});

// 新入口绕开公共函数就又会各有各的失败表现,曾有两处自己直接调 bridge。
await test('界面组件只能通过 openTargetInExplorer 打开文件夹', () => {
  const root = new URL('../components/', import.meta.url);
  for (const name of readdirSync(root, { recursive: true })) {
    if (!/\.jsx?$/.test(name)) continue;
    const source = readFileSync(new URL(String(name).replaceAll('\\', '/'), root), 'utf8');
    assert.doesNotMatch(source, /aceDesktop_openInExplorer|\.openInExplorer\(/, String(name));
    if (/\bopenTargetInExplorer\(/.test(source) && !/export async function openTargetInExplorer/.test(source)) {
      assert.match(source, /import \{ openTargetInExplorer \} from/, `${name} 用了却没有 import`);
    }
  }
});
