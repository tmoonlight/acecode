// 插件特效:只在「用户自己发起的一轮对话」结束时播放。
//
// 回合结束信号(ChatView 的 onTurnCompleted)在加载历史、断线补拉时也会派发,页面上还可能
// 同时有两个 ChatView 实例,所以发送消息时先记下「这个会话有一轮用户回合在跑」,结束时
// 只消费一次。特效页面放进只允许脚本的隔离框,宿主注入的 CSP 禁止任何网络请求。

export const PLUGIN_TURN_END_EVENT = 'acecode:plugin-turn-end';

// 回合可能跑很久,但超过这个时长还没收到结束信号,多半是会话被切走、错过了结束;
// 之后再打开这个会话时不该补放。
export const USER_TURN_MARK_TTL_MS = 6 * 60 * 60 * 1000;

export function createUserTurnTracker({ now = () => Date.now(), ttlMs = USER_TURN_MARK_TTL_MS } = {}) {
  const pending = new Map();
  const prune = () => {
    const cutoff = now() - ttlMs;
    for (const [sid, startedAt] of pending) {
      if (startedAt < cutoff) pending.delete(sid);
    }
  };
  return {
    noteStarted(sessionId) {
      const sid = String(sessionId || '');
      if (!sid) return;
      prune();
      pending.set(sid, now());
    },
    cancel(sessionId) {
      pending.delete(String(sessionId || ''));
    },
    consumeCompleted(sessionId) {
      const sid = String(sessionId || '');
      if (!sid) return false;
      prune();
      if (!pending.has(sid)) return false;
      pending.delete(sid);
      return true;
    },
    size() {
      return pending.size;
    },
  };
}

const defaultTracker = createUserTurnTracker();

export function noteUserTurnStarted(sessionId) {
  defaultTracker.noteStarted(sessionId);
}

export function cancelUserTurn(sessionId) {
  defaultTracker.cancel(sessionId);
}

// 回合结束时调用:是用户发起的回合才广播一次特效事件。workspace 是会话所在工作区的 hash,
// 特效按这个工作区的分层启用状态取(没有工作区时只看全局)。
export function announceTurnCompleted(sessionId, workspace = '', target = globalThis.window) {
  if (!defaultTracker.consumeCompleted(sessionId)) return false;
  if (typeof target?.dispatchEvent !== 'function' || typeof CustomEvent !== 'function') return false;
  target.dispatchEvent(new CustomEvent(PLUGIN_TURN_END_EVENT, {
    detail: { sessionId: String(sessionId || ''), workspace: String(workspace || ''), event: 'Stop' },
  }));
  return true;
}

// 会话引用里的工作区 hash;'__local__' 是没有注册工作区时的占位,不当工作区用。
export function pluginEffectWorkspace(ref) {
  const hash = String(ref?.workspaceHash || ref?.workspace_hash || '');
  return hash && hash !== '__local__' ? hash : '';
}

export function pluginEffectQuery({ session = '', workspace = '' } = {}) {
  const params = new URLSearchParams();
  if (session) params.set('session', String(session));
  if (workspace) params.set('workspace', String(workspace));
  const text = params.toString();
  return text ? '?' + text : '';
}

export function normalizeEffectList(data) {
  const raw = Array.isArray(data?.effects) ? data.effects : [];
  const out = [];
  for (const item of raw) {
    const plugin = String(item?.plugin || '');
    const name = String(item?.name || '');
    if (!plugin || !name) continue;
    const events = Array.isArray(item?.events) ? item.events.map(String) : [];
    const duration = Number(item?.durationMs);
    out.push({
      plugin,
      name,
      events,
      durationMs: Number.isFinite(duration) ? Math.min(15000, Math.max(500, duration)) : 4000,
    });
  }
  return out;
}

export function effectsForEvent(effects, event) {
  return (Array.isArray(effects) ? effects : []).filter((effect) => effect.events.includes(event));
}

// 不允许任何网络请求:图片、字体、脚本、样式都只能内联。
export const PLUGIN_EFFECT_CSP =
  "default-src 'none'; script-src 'unsafe-inline'; style-src 'unsafe-inline'; img-src data: blob:; font-src data:; media-src data: blob:";

// 覆盖层必须透明:页面声明的配色方案和外层不一致时,Chromium 会给 iframe 垫一层不透明底色。
const PLUGIN_EFFECT_BASE_STYLE =
  '<style>html,body{background:transparent!important;color-scheme:normal!important}</style>';

// CSP 必须是文档里的第一个元素:放在插件自己的 <html> / <head> 之前,页面里任何位置的
// 脚本都在它之后解析;后面重复出现的 <html> / <head> 起始标签会被浏览器合并忽略。
export function buildPluginEffectSrcdoc(html) {
  const meta = `<meta http-equiv="Content-Security-Policy" content="${PLUGIN_EFFECT_CSP}">${PLUGIN_EFFECT_BASE_STYLE}`;
  const body = String(html || '').replace(/^\s*<!doctype[^>]*>/i, '');
  return '<!doctype html>' + meta + body;
}

export function pluginEffectKey(effect, sequence) {
  return `${effect.plugin}:${effect.name}:${sequence}`;
}
