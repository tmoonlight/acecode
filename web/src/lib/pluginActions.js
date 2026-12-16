// 插件设置页按钮(openspec add-plugin-settings-actions):运行编号、出错与结束时的提示文字。
// 运行事件经本机 WebSocket 推 plugin_action;页面只处理自己发起的那些(按 runId 认)。

const RUN_ID_PATTERN = /^[A-Za-z0-9_-]{1,64}$/;

export function newPluginRunId(random = Math.random, now = Date.now) {
  const id = `run-${now().toString(36)}-${random().toString(36).slice(2, 10)}`;
  return RUN_ID_PATTERN.test(id) ? id : `run-${now().toString(36)}`;
}

// command 动作还没确认过:服务端回 409 ACTION_NEEDS_TRUST 和实际命令行。是就返回命令行,否则 null。
export function actionTrustCommand(error) {
  if (error?.status !== 409 || error?.body?.error !== 'ACTION_NEEDS_TRUST') return null;
  return String(error.body.command || '');
}

export function pluginActionErrorText(error) {
  const code = String(error?.body?.error || '');
  const message = String(error?.body?.message || error?.message || error || '');
  switch (code) {
    case 'CONNECTOR_NOT_RUNNING': return '消息通道没有连接';
    case 'PLUGIN_NOT_ENABLED': return '插件未启用';
    case 'LOCAL_ONLY': return '只能在这台电脑上操作';
    case 'ACTION_START_FAILED': return `程序没能启动：${message}`;
    default: return message;
  }
}

// plugin_action 的 exit 事件给用户看的一句话;{ kind: '' } 表示不用提示(用户自己停的、成功且没话说)。
export function pluginActionExitNotice(payload) {
  const reason = String(payload?.reason || '');
  const message = String(payload?.message || '');
  if (reason === 'stopped') return { kind: '', text: '' };
  if (reason === 'result') {
    if (payload?.ok === false) return { kind: 'err', text: message || '运行失败' };
    return message ? { kind: 'ok', text: message } : { kind: '', text: '' };
  }
  if (reason === 'timeout') return { kind: 'err', text: '运行超时' };
  if (reason === 'start_failed') return { kind: 'err', text: '程序没能启动' };
  if (reason === 'exit_code') return { kind: 'err', text: `程序退出码 ${Number(payload?.exitCode)}` };
  return { kind: '', text: '' };
}

// notify 事件的 level → 提示的 kind。
export function pluginNotifyKind(level) {
  if (level === 'ok') return 'ok';
  if (level === 'error') return 'err';
  return 'info';
}

// connector / url 动作的接口返回:要打开的网址与要提示的话。
export function pluginActionReplyEffects(reply) {
  const openUrl = typeof reply?.openUrl === 'string' && /^https?:\/\//i.test(reply.openUrl) ? reply.openUrl : '';
  const message = typeof reply?.message === 'string' ? reply.message : '';
  if (reply?.ok === false) return { openUrl, notice: { kind: 'err', text: message || '运行失败' } };
  return { openUrl, notice: message ? { kind: 'ok', text: message } : null };
}
