// 侧栏「共享任务」分区:别人分享给我、我已经确认连接过的会话(daemon 里叫已保存对端)。
//
// 分区只列还能打开的:邀请没过期,且分享方没有撤销。失效的不占位置,仍可在
// 「已存在的链接」对话框里看到并删除。列表来自本机 daemon 的 /api/peers,对端凭据
// 只在 daemon 里,这里拿到的只有尾号。

export const SHARED_TASKS_CHANGED_EVENT = 'acecode:peers-changed';
export const OPEN_SHARED_TASK_EVENT = 'acecode:open-shared-task';

const DEAD_STATUSES = new Set(['expired', 'invalid']);

function expiresAtSeconds(peer) {
  const value = Number(peer?.expires_at);
  return Number.isFinite(value) ? value : 0;
}

export function sharedTaskIsActive(peer, nowMs = Date.now()) {
  if (!peer || typeof peer !== 'object' || typeof peer.id !== 'string' || !peer.id) return false;
  if (DEAD_STATUSES.has(peer.status)) return false;
  return expiresAtSeconds(peer) * 1000 > nowMs;
}

export function activeSharedTasks(peers, nowMs = Date.now()) {
  return (Array.isArray(peers) ? peers : []).filter((peer) => sharedTaskIsActive(peer, nowMs));
}

// 下一条共享任务过期的时刻(毫秒),没有则 0;用来定时把过期的行从侧栏拿掉。
export function nextSharedTaskExpiryMs(peers, nowMs = Date.now()) {
  let next = 0;
  for (const peer of activeSharedTasks(peers, nowMs)) {
    const at = expiresAtSeconds(peer) * 1000;
    if (!next || at < next) next = at;
  }
  return next;
}

// 导航用的引用。顶层不能带 id / sessionId:那两个字段在整个界面里都表示「本机会话」,
// 带上就会被当成本机会话去恢复、置顶、归档。
// revision 标的是「哪一条邀请」:对方给了同一个会话的新链接(换权限、旧的过期或被撤销后
// 重发),daemon 更新的是同一条已保存对端,id 不变。页面按 revision 重建连接,否则
// 正开着的页面会一直停在旧链接的状态上。
export function sharedTaskRef(peer) {
  if (!peer || typeof peer !== 'object' || typeof peer.id !== 'string' || !peer.id) return null;
  const suffix = typeof peer.credential_suffix === 'string' ? peer.credential_suffix : '';
  const expiresAt = Number.isFinite(Number(peer.expires_at)) ? Number(peer.expires_at) : 0;
  return {
    peer: {
      id: peer.id,
      owner: typeof peer.owner === 'string' ? peer.owner : '',
      title: typeof peer.title === 'string' ? peer.title : '',
      allow_questions: peer.allow_questions === true,
      revision: typeof peer.revision === 'string' ? peer.revision : `${suffix}:${expiresAt}`,
    },
  };
}

// 共享会话页的 React key:换了对端或换了邀请都重新挂载。
export function sharedTaskViewKey(ref) {
  const peer = ref && typeof ref === 'object' ? ref.peer : null;
  return peer && typeof peer.id === 'string' ? `${peer.id}#${peer.revision || ''}` : '';
}

export function sharedTaskIdOfRef(ref) {
  const id = ref && typeof ref === 'object' ? ref.peer?.id : '';
  return typeof id === 'string' ? id : '';
}

export function sharedTaskTitle(peer) {
  return (typeof peer?.title === 'string' && peer.title.trim()) || '未命名会话';
}

export function notifySharedTasksChanged(target = globalThis.window) {
  target?.dispatchEvent?.(new Event(SHARED_TASKS_CHANGED_EVENT));
}

export function openSharedTask(peer, target = globalThis.window) {
  target?.dispatchEvent?.(new CustomEvent(OPEN_SHARED_TASK_EVENT, { detail: { peer } }));
}
