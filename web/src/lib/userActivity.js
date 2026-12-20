// 用户在本页面发出消息(发送、插话、编辑重发、重试)的信号。只有人的操作才发:
// 后台任务叫醒、定时任务、预测消息都不经过这里。
export const USER_ACTIVITY_EVENT = 'acecode:user-activity';

export function announceUserActivity(target = globalThis.window) {
  if (typeof target?.dispatchEvent !== 'function' || typeof Event !== 'function') return;
  target.dispatchEvent(new Event(USER_ACTIVITY_EVENT));
}
