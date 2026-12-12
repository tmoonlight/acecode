// 页面级消息通道状态(channelBindings.js)与它的三个使用处:会话右键菜单、顶栏图标、App 接线。
import assert from 'node:assert/strict';
import fs from 'node:fs';
import path from 'node:path';
import { fileURLToPath } from 'node:url';
import { channelBindings, connectChannelBindings, subscribeChannelBindings } from './channelBindings.js';
import { sessionChannelLabel, switchableChannels } from './channelsSettings.js';
import { buildDesktopContextMenuItems, DESKTOP_CONTEXT_ACTIONS } from './desktopContextMenu.js';

const srcRoot = path.resolve(path.dirname(fileURLToPath(import.meta.url)), '..');

function source(relativePath) {
  return fs.readFileSync(path.join(srcRoot, relativePath), 'utf8').replace(/\r\n?/g, '\n');
}

async function run(name, fn) {
  try {
    await fn();
    console.log(`[pass] ${name}`);
  } catch (error) {
    console.error(`[fail] ${name}`);
    throw error;
  }
}

const settle = () => new Promise((resolve) => { setTimeout(resolve, 0); });
const telegram = (sessionId) => ({
  platform: 'telegram',
  owner_chat: { session_id: sessionId },
  bindings: sessionId ? [{ key: 'k1', session_id: sessionId }] : [],
});

function emit(connection, type, payload = {}) {
  connection.dispatchEvent(new CustomEvent('message', { detail: { type, payload } }));
}

// 场景:页面登录后取快照,之后 daemon 推送换绑,再断开。
// 期望:菜单与图标的数据跟着变并通知订阅者;断开后不再响应推送。
await run('取快照后跟随 channels_state 推送', async () => {
  const connection = new EventTarget();
  let notified = 0;
  const unsubscribe = subscribeChannelBindings(() => { notified += 1; });
  const disconnect = connectChannelBindings(connection, {
    getChannels: async () => ({ platforms: [telegram('s1')] }),
  });
  await settle();
  assert.equal(sessionChannelLabel(channelBindings(), 's1'), '已绑定到 Telegram');
  emit(connection, 'channels_state', telegram('s2'));
  assert.equal(sessionChannelLabel(channelBindings(), 's1'), '');
  assert.equal(switchableChannels(channelBindings(), 's2')[0].active, true);
  assert.equal(notified, 2);
  emit(connection, 'session_updated', { id: 's1' });
  assert.equal(notified, 2);
  emit(connection, 'channels_state', telegram(''));
  assert.equal(switchableChannels(channelBindings(), 's2')[0].active, false);
  assert.equal(sessionChannelLabel(channelBindings(), 's2'), '');
  assert.equal(notified, 3);
  disconnect();
  unsubscribe();
  emit(connection, 'channels_state', telegram('s3'));
  assert.equal(sessionChannelLabel(channelBindings(), 's3'), '');
});

// 场景:快照请求还在路上,daemon 已经推送了更新的绑定,随后旧快照才返回。
// 期望:旧快照不覆盖推送,并且再取一次。
await run('请求途中的推送不被旧快照盖掉', async () => {
  const connection = new EventTarget();
  const replies = [];
  const disconnect = connectChannelBindings(connection, {
    getChannels: () => new Promise((resolve) => { replies.push(resolve); }),
  });
  emit(connection, 'channels_state', telegram('new'));
  replies[0]({ platforms: [telegram('old')] });
  await settle();
  assert.equal(switchableChannels(channelBindings(), 'new')[0].active, true);
  assert.equal(replies.length, 2);
  replies[1]({ platforms: [telegram('new')] });
  await settle();
  assert.equal(switchableChannels(channelBindings(), 'new')[0].active, true);
  assert.equal(replies.length, 2);
  disconnect();
});

// 场景:平台有增减(装了带通道的插件)、断线后重新连上;取快照被拒(远程客户端 403)。
// 期望:前两种都重新取整份快照;被拒时不抛错、保留现状。
await run('平台增减与重连时重新取快照,被拒时静默', async () => {
  const connection = new EventTarget();
  let calls = 0;
  const disconnect = connectChannelBindings(connection, {
    getChannels: async () => {
      calls += 1;
      if (calls === 3) throw new Error('403');
      return { platforms: [telegram(`s${calls}`)] };
    },
  });
  await settle();
  emit(connection, 'channels_platforms');
  await settle();
  assert.equal(switchableChannels(channelBindings(), 's2')[0].active, true);
  connection.dispatchEvent(new Event('open'));
  await settle();
  assert.equal(calls, 3);
  assert.equal(switchableChannels(channelBindings(), 's2')[0].active, true);
  disconnect();
});

const sessionTarget = {
  type: 'session', sessionId: 's1', workspaceHash: 'w1', workspacePath: 'C:/p', title: 'T', canArchive: true,
};

// 场景:右键会话行,有两个平台在运行,QQ 正连着这个会话。
// 期望:「消息通道」在归档之前,二级菜单每个平台一项、key 互不相同,只有 QQ 打勾,
// 每项带着目标会话与平台。
await run('会话菜单列出可切换的消息通道', () => {
  const items = buildDesktopContextMenuItems({
    sessionTarget,
    sessionChannels: [
      { platform: 'qq', label: 'QQ', active: true },
      { platform: 'telegram', label: 'Telegram', active: false },
    ],
  });
  const ids = items.map((item) => item.id);
  const index = ids.indexOf(DESKTOP_CONTEXT_ACTIONS.SESSION_CHANNELS);
  assert.equal(ids[index + 1], DESKTOP_CONTEXT_ACTIONS.ARCHIVE_SESSION);
  const { children } = items[index];
  assert.deepEqual(children.map((child) => [child.id, child.key, child.label, !!child.checked]), [
    [DESKTOP_CONTEXT_ACTIONS.SWITCH_SESSION_CHANNEL, 'qq', 'QQ', true],
    [DESKTOP_CONTEXT_ACTIONS.SWITCH_SESSION_CHANNEL, 'telegram', 'Telegram', false],
  ]);
  assert.deepEqual(
    [children[1].target.channel, children[1].target.sessionId, children[1].target.workspaceHash],
    ['telegram', 's1', 'w1'],
  );
});

// 场景:没有消息通道在运行(没配置、没连上,或远程客户端)。期望:菜单里没有「消息通道」。
await run('没有运行中的通道时不出现菜单项', () => {
  const items = buildDesktopContextMenuItems({ sessionTarget, sessionChannels: [] });
  assert.equal(items.some((item) => item.id === DESKTOP_CONTEXT_ACTIONS.SESSION_CHANNELS), false);
});

// 场景:/rc 删除后顶栏的电脑图标也没了,只剩侧栏有。
// 期望:顶栏按同一份状态显示图标;别人分享的会话页不显示;App 登录后接上状态。
await run('顶栏图标与 App 接线', () => {
  const titleBar = source('components/SessionTitleBar.jsx');
  assert.ok(titleBar.includes('{!auxiliaryTitle && <ChannelSessionIcon sessionId='));
  assert.ok(source('components/ChannelSessionIcon.jsx').includes('<VsIcon name="computer"'));
  const app = source('App.jsx');
  assert.ok(app.includes("import { connectChannelBindings } from './lib/channelBindings.js';"));
  assert.ok(app.includes("authState === 'ok' ? connectChannelBindings(connection, api)"));
});
