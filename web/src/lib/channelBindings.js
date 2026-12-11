// 页面级的消息通道状态:会话右键菜单的「消息通道」与顶栏的电脑图标都从这里取。
// App 登录后接上连接(connectChannelBindings);远程客户端取不到通道(403),状态一直为空,
// 菜单项与图标自然不出现。
import { applyChannelsEvent, normalizeChannelsSnapshot } from './channelsSettings.js';

let state = normalizeChannelsSnapshot(null);
const listeners = new Set();

export function channelBindings() {
  return state;
}

export function subscribeChannelBindings(listener) {
  listeners.add(listener);
  return () => listeners.delete(listener);
}

function publish(next) {
  if (next === state) return;
  state = next;
  for (const listener of [...listeners]) listener();
}

export function connectChannelBindings(connection, api) {
  let stopped = false;
  let loading = false;
  let stale = false;
  const load = async () => {
    // 请求途中又有变化:先到的推送可能比返回的快照新,取完再取一次。
    if (loading) {
      stale = true;
      return;
    }
    loading = true;
    do {
      stale = false;
      try {
        const snapshot = normalizeChannelsSnapshot(await api.getChannels());
        if (!stopped && !stale) publish(snapshot);
      } catch {
        // 远程客户端没有权限,或 daemon 暂时不可达(重连后会再取)。
      }
    } while (stale && !stopped);
    loading = false;
  };
  const onMessage = (event) => {
    const message = event.detail || {};
    if (message.type === 'channels_platforms') {
      load();
      return;
    }
    if (message.type !== 'channels_state') return;
    if (loading) stale = true;
    publish(applyChannelsEvent(state, message));
  };
  connection.addEventListener('message', onMessage);
  connection.addEventListener('open', load);  // 断线期间的推送已经丢了
  load();
  return () => {
    stopped = true;
    connection.removeEventListener('message', onMessage);
    connection.removeEventListener('open', load);
  };
}
