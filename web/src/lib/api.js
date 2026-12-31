// HTTP 客户端封装:自动带 X-ACECode-Token,JSON 编解码,错误抛 ApiError。
//
// 共享 daemon 模型: workspace 是 API/session 数据,不是 daemon 端口归属。
// setBase({port, token}) 仍保留给 standalone/desktop bootstrap 与兼容场景。

import { getToken } from './auth.js';
import { recordSessionHistoryBytes, trackSessionHistoryRequest } from './sessionOpenDiagnostics.js';
import { createSideChatStream } from './sideChatStream.js';
import { mcpScopeQuery } from './mcpServers.js';
import { memoryEntryPath, memoryOverviewPath, memoryResetBody } from './memorySettings.js';
import { cancelUserTurn, noteUserTurnStarted, pluginEffectQuery } from './pluginEffects.js';
import { announceUserActivity } from './userActivity.js';

export class ApiError extends Error {
  constructor(status, body) {
    // 后端 4xx/5xx 通常返回 {error: "<CODE>", message: "<human msg>"}。
    // 把 error 抽出到 .code,把 message 抽出到 .message,前端可走 errors.js 做 i18n;
    // 拿不到结构化字段时退到原 JSON.stringify(body) 兜底,保留旧行为。
    const code = body && typeof body === 'object' ? body.error : undefined;
    const friendly = body && typeof body === 'object' ? body.message : undefined;
    const text = friendly || (typeof body === 'string' ? body : JSON.stringify(body));
    super(`HTTP ${status}: ${text}`);
    this.status = status;
    this.body   = body;
    this.code   = code || undefined;
  }
}

let _baseOrigin = '';
let _baseToken  = '';

// Cache consumers need to recognize independently-created clients that resolve
// to the same daemon without serializing credentials into a public key. Keep
// the credential -> opaque object registry private to this module.
const API_CONNECTION_SCOPE = Symbol('acecode.apiConnectionScope');
const connectionScopesByOrigin = new Map();

export function setBase({ port, token }) {
  if (port) _baseOrigin = `${location.protocol}//127.0.0.1:${port}`;
  if (token != null) _baseToken = token;
}

function baseOrigin(base) {
  if (!base) return _baseOrigin;
  if (base.origin) return base.origin;
  if (base.port) return `${location.protocol}//127.0.0.1:${base.port}`;
  return _baseOrigin;
}

function baseToken(base) {
  if (base && base.token != null) return base.token;
  return _baseToken || getToken() || '';
}

function connectionScopeForBase(base) {
  const origin = String(baseOrigin(base) || '');
  const token = String(baseToken(base) || '');
  let scopesByToken = connectionScopesByOrigin.get(origin);
  if (!scopesByToken) {
    scopesByToken = new Map();
    connectionScopesByOrigin.set(origin, scopesByToken);
  }
  let scope = scopesByToken.get(token);
  if (!scope) {
    scope = Object.freeze({});
    scopesByToken.set(token, scope);
  }
  return scope;
}

export function apiConnectionScope(client) {
  if (!client || (typeof client !== 'object' && typeof client !== 'function')) {
    throw new TypeError('API client is required');
  }
  const resolveScope = client[API_CONNECTION_SCOPE];
  return typeof resolveScope === 'function' ? resolveScope() : client;
}

function fullUrl(path, base) {
  const origin = baseOrigin(base);
  return origin ? origin + path : path;
}

function channelSessionPath(platform, sessionId) {
  return `/api/channels/${encodeURIComponent(platform)}/sessions/${encodeURIComponent(sessionId)}`;
}

function sessionsPath(path, opts = {}) {
  const qs = new URLSearchParams();
  if (opts && opts.archived) qs.set('archived', '1');
  if (opts?.scope === 'no-workspace') qs.set('scope', 'no-workspace');
  // 后台任务反查:只返回该父会话派生的 spawn_subagent 子会话。
  if (opts && opts.parent) qs.set('parent', String(opts.parent));
  const limit = Number(opts?.limit);
  if (Number.isFinite(limit) && limit > 0) qs.set('limit', String(Math.floor(limit)));
  const text = qs.toString();
  return text ? `${path}?${text}` : path;
}

function sidebarSessionsPath(hash, opts = {}) {
  const path = hash ? `/api/workspaces/${encodeURIComponent(hash)}/session-sidebar` : '/api/session-sidebar';
  const qs = new URLSearchParams();
  if (Number(opts.limit) > 0) qs.set('limit', String(Math.floor(opts.limit)));
  if (opts.expanded?.length) qs.set('expanded', JSON.stringify(opts.expanded));
  if (opts.reveal) qs.set('reveal', String(opts.reveal));
  // 服务端先按这个方式排顶层行再切页;不带就是手动顺序。
  if (opts.sort) qs.set('sort', String(opts.sort));
  // 上次拿到的内容指纹;内容没变时服务端只回 { unchanged: true }(见 sidebarTaskListPoll.js)。
  if (opts.ifRevision) qs.set('if_revision', String(opts.ifRevision));
  // WebView 110 has URLSearchParams, but not its newer size property.
  const text = qs.toString();
  return text ? `${path}?${text}` : path;
}

function usagePath(opts = {}) {
  const qs = new URLSearchParams();
  if (opts.days != null) qs.set('days', String(opts.days));
  if (opts.workspace) qs.set('workspace', String(opts.workspace));
  if (opts.timezoneOffsetMinutes != null) {
    qs.set('timezone_offset_minutes', String(opts.timezoneOffsetMinutes));
  }
  const text = qs.toString();
  return text ? `/api/usage?${text}` : '/api/usage';
}

// 定时任务列表。limit = 只要最新的几个,summary = 不带提示词,ifRevision = 上次拿到的
// 内容指纹(没变时服务端只回 { unchanged: true })。都不传 = 全部任务的完整内容。
export function loopsPath(options = {}) {
  const qs = new URLSearchParams();
  if (options.summary) qs.set('summary', '1');
  if (Number(options.limit) > 0) qs.set('limit', String(Math.trunc(Number(options.limit))));
  if (options.ifRevision) qs.set('if_revision', String(options.ifRevision));
  const text = qs.toString();
  return text ? `/api/loops?${text}` : '/api/loops';
}

function expertsPath(workspaceHash = '', id = '') {
  const base = id ? `/api/experts/${encodeURIComponent(id)}` : '/api/experts';
  const hash = String(workspaceHash || '').trim();
  return hash ? `${base}?workspace=${encodeURIComponent(hash)}` : base;
}

export function expertCapabilitiesPath(workspaceHash = '') {
  const hash = String(workspaceHash || '').trim();
  const base = '/api/experts/capabilities';
  return hash ? `${base}?workspace=${encodeURIComponent(hash)}` : base;
}

function desktopFeedbackSessionsPath(limit = 20) {
  const n = Number.isFinite(Number(limit)) ? Math.max(1, Math.min(100, Number(limit))) : 20;
  return `/api/feedback/desktop/recent-sessions?limit=${encodeURIComponent(String(n))}`;
}

function sessionUserMessageSearchPath(query = '', limit = 50, options = {}) {
  const qs = new URLSearchParams();
  qs.set('q', String(query || ''));
  const n = Number.isFinite(Number(limit)) ? Math.max(1, Math.min(100, Number(limit))) : 50;
  qs.set('limit', String(n));
  if (options.requestId) qs.set('request_id', String(options.requestId));
  return `/api/session-search/user-messages?${qs.toString()}`;
}

function sessionCatalogSearchPath(options = {}) {
  const qs = new URLSearchParams();
  const query = String(options.query || '').trim();
  if (query) qs.set('q', query);
  if (options.limit != null) {
    const n = Number.isFinite(Number(options.limit))
      ? Math.max(1, Math.min(100, Math.trunc(Number(options.limit))))
      : 50;
    qs.set('limit', String(n));
  }
  if (options.requestId) qs.set('request_id', String(options.requestId));
  if (options.cursor) qs.set('cursor', String(options.cursor));
  const queryString = qs.toString();
  return queryString
    ? `/api/session-search/sessions?${queryString}`
    : '/api/session-search/sessions';
}

function sessionMessagesPath(id, since = 0, base = null, workspaceHash = '') {
  const params = new URLSearchParams();
  if (since && typeof since === 'object') {
    for (const key of ['limit', 'before', 'after', 'from_position', 'from_ordinal']) {
      if (since[key] !== undefined && since[key] !== null && since[key] !== '') params.set(key, String(since[key]));
    }
  } else {
    params.set('since', String(since));
  }
  const effectiveWorkspaceHash = String(
    workspaceHash || base?.workspaceHash || base?.workspace_hash || '',
  ).trim();
  if (effectiveWorkspaceHash) params.set('workspace', effectiveWorkspaceHash);
  return `/api/sessions/${encodeURIComponent(id)}/messages?${params.toString()}`;
}

export function sessionTrajectoryPath(id, options = {}, base = null) {
  const params = new URLSearchParams();
  const nonNegativeInteger = (value, fallback) => {
    const parsed = Number(value);
    return Number.isFinite(parsed) && parsed >= 0
      ? Math.trunc(parsed)
      : fallback;
  };
  params.set('after', String(nonNegativeInteger(options.after, 0)));
  params.set('legacy_after', String(nonNegativeInteger(options.legacyAfter, 0)));
  if (options.tail) params.set('tail', '1');
  if (Object.prototype.hasOwnProperty.call(options, 'before')) {
    params.set('before', String(nonNegativeInteger(options.before, 0)));
  }
  if (Object.prototype.hasOwnProperty.call(options, 'legacyBefore')) {
    params.set('legacy_before', String(nonNegativeInteger(options.legacyBefore, 0)));
  }
  params.set('limit', String(Math.max(
    1,
    Math.min(1000, nonNegativeInteger(options.limit, 250) || 250),
  )));
  const hasWorkspaceOverride = Object.prototype.hasOwnProperty.call(
    options,
    'workspaceHash',
  );
  const effectiveWorkspaceHash = String(
    hasWorkspaceOverride
      ? options.workspaceHash || ''
      : base?.workspaceHash || base?.workspace_hash || '',
  ).trim();
  if (effectiveWorkspaceHash) params.set('workspace', effectiveWorkspaceHash);
  return `/api/sessions/${encodeURIComponent(id)}/trajectory?${params.toString()}`;
}

export function sessionDraftPath(id, workspaceHash = '') {
  const sid = encodeURIComponent(id);
  const hash = String(workspaceHash || '').trim();
  if (hash) {
    return `/api/workspaces/${encodeURIComponent(hash)}/sessions/${sid}/draft`;
  }
  return `/api/sessions/${sid}/draft`;
}

export function workspaceDraftPath(workspaceHash = '') {
  return `/api/workspaces/${encodeURIComponent(workspaceHash || '__no_workspace__')}/draft`;
}

export function workspaceDraftRequestOptions(draft) {
  // Fetch keepalive bodies are limited to 64 KiB. Larger pasted drafts must
  // still autosave normally instead of failing every request with TypeError.
  return { keepalive: new TextEncoder().encode(JSON.stringify(draft)).byteLength <= 64 * 1024 };
}

export function sessionTodosPath(id, workspaceHash = '') {
  const sid = encodeURIComponent(id);
  const hash = String(workspaceHash || '').trim();
  if (hash) {
    return `/api/workspaces/${encodeURIComponent(hash)}/sessions/${sid}/todos`;
  }
  return `/api/sessions/${sid}/todos`;
}

export function sessionTitlePath(id, workspaceHash = '') {
  const sid = encodeURIComponent(id);
  const hash = String(workspaceHash || '').trim();
  if (hash) {
    return `/api/workspaces/${encodeURIComponent(hash)}/sessions/${sid}/title`;
  }
  return `/api/sessions/${sid}/title`;
}

// 默认请求超时。裸 fetch 没有超时:daemon 只要有一次不返回(卡在全局
// app_config_mu 上、卡在同步 SessionStart hook 上、TCP 半开),调用方的
// promise 就永远不 settle。对持全屏导航遮罩的 resumeAndOpenSession 来说,
// 这等于整个界面永久吃掉所有点击和按键,用户只能从托盘杀进程。
export const DEFAULT_REQUEST_TIMEOUT_MS = 30000;

// timeoutMs = 0 表示不设超时。仅用于「合法地会阻塞很久」的端点:
//   - 后端弹原生模态框、等用户操作(选目录 / 导出)
//   - 后端跑一次完整的模型往返(side question)
//   - 后端检查并启动可由独立任务接口取消的程序升级
// 其余端点一律走默认超时。
const NO_TIMEOUT = 0;
const LLM_ROUNDTRIP_TIMEOUT_MS = 600000;
// 粘贴的文本块上传 / 读取:单段最多 24 MiB(base64 后约 32 MB),远程 Web 慢网
// 下默认 30 秒传不完。仍用有限值,不归入上面「合法地会阻塞很久」的无超时端点。
// pastedText.js 以同名常量重新导出,粘贴相关代码统一从那里取。
export const PASTED_TEXT_UPLOAD_TIMEOUT_MS = 5 * 60 * 1000;
// 首条消息带着建 worktree 的意图时,daemon 在这次请求里同步建好 worktree 才返回
// (git worktree add 自身上限 120 秒,之后还有稀疏检出和文件复制)。走默认 30 秒的话,
// 大仓库会出现「界面报发送失败、daemon 却照常建完并开始回合」。仍用有限值。
export const WORKTREE_CREATE_TIMEOUT_MS = 5 * 60 * 1000;

function workspaceDraftAttachmentsPath(workspaceHash = '') {
  return `${workspaceDraftPath(workspaceHash)}/attachments`;
}

export function workspaceDraftAttachmentBlobPath(workspaceHash, attachmentId) {
  return `${workspaceDraftAttachmentsPath(workspaceHash)}/${encodeURIComponent(attachmentId)}/blob`;
}

function timeoutOptions(options = {}, defaultTimeoutMs = undefined) {
  const timeoutMs = options?.timeoutMs !== undefined ? options.timeoutMs : defaultTimeoutMs;
  return {
    ...(timeoutMs !== undefined ? { timeoutMs } : {}),
    ...(options?.signal ? { signal: options.signal } : {}),
  };
}

async function request(method, path, body, base, options = {}) {
  const historyMeasurement = method === 'GET' ? trackSessionHistoryRequest(path) : null;
  const headers = {};
  const token = baseToken(base);
  if (token) headers['X-ACECode-Token'] = token;
  if (body !== undefined) headers['Content-Type'] = options.contentType || (options.rawBody ? 'application/zip' : 'application/json');

  const rawTimeout = options.timeoutMs;
  const timeoutMs = rawTimeout === undefined
    ? DEFAULT_REQUEST_TIMEOUT_MS
    : Number(rawTimeout) || 0;

  const externalSignal = options.signal || null;
  const controller = typeof AbortController === 'function' ? new AbortController() : null;
  let timedOut = false;
  let externallyAborted = !!externalSignal?.aborted;
  const abortFromExternal = () => {
    externallyAborted = true;
    controller?.abort();
  };
  if (externalSignal && !externalSignal.aborted) {
    externalSignal.addEventListener('abort', abortFromExternal, { once: true });
  } else if (externallyAborted) {
    controller?.abort();
  }
  const timer = (controller && timeoutMs > 0)
    ? setTimeout(() => {
      timedOut = true;
      controller.abort();
    }, timeoutMs)
    : null;

  try {
    const resp = await fetch(fullUrl(path, base), {
      method,
      headers,
      body: body === undefined ? undefined : options.rawBody ? body : JSON.stringify(body),
      ...(options.keepalive ? { keepalive: true } : {}),
      ...(controller
        ? { signal: controller.signal }
        : (externalSignal ? { signal: externalSignal } : {})),
    });
    if (resp.ok && options.responseType === 'blob') return await resp.blob();
    // 附件正文按原样读成字符串,不按 Content-Type 猜 JSON(粘贴的文本可能恰好是 JSON)。
    if (resp.ok && options.responseType === 'text') return await resp.text();
    if (historyMeasurement) {
      recordSessionHistoryBytes(historyMeasurement, resp.headers.get('Content-Length'));
    }
    const ctype = resp.headers.get('Content-Type') || '';
    let parsed = null;
    if (resp.status !== 204 && ctype.includes('application/json')) {
      parsed = await resp.json().catch(() => null);
    } else if (resp.status !== 204) {
      parsed = await resp.text().catch(() => '');
    }
    if (!resp.ok) throw new ApiError(resp.status, parsed);
    return parsed;
  } catch (e) {
    // 超时统一转成 ApiError(408) 并带上 TIMEOUT code,让调用方能走既有的
    // ApiError 分支(errors.js 查文案 + toast + 重试),而不是撞上一个语义
    // 不明的 DOMException。
    if (e && e.name === 'AbortError') {
      if (externallyAborted || externalSignal?.aborted) throw e;
      if (!timedOut) throw e;
      throw new ApiError(408, { error: 'TIMEOUT', message: '请求超时,请重试' });
    }
    throw e;
  } finally {
    if (timer !== null) clearTimeout(timer);
    externalSignal?.removeEventListener?.('abort', abortFromExternal);
  }
}

const fileQuery = (cwd, path) => `cwd=${encodeURIComponent(cwd)}&path=${encodeURIComponent(path)}`;

// 正文是二进制的请求;出错时与 request 一样抛 ApiError。
async function binaryRequest(method, path, body, base) {
  const headers = {};
  const token = baseToken(base);
  if (token) headers['X-ACECode-Token'] = token;
  if (body !== undefined) headers['Content-Type'] = 'application/octet-stream';
  const resp = await fetch(fullUrl(path, base), { method, headers, body });
  if (resp.ok) return resp;
  const json = (resp.headers.get('Content-Type') || '').includes('application/json');
  const detail = await (json ? resp.json() : resp.text()).catch(() => null);
  throw new ApiError(resp.status, detail);
}

export function createApi(base = null) {
  const client = {
    getInviteClipboardPreference: () => request('GET', '/api/config/desktop-clipboard', undefined, base),
    setInviteClipboardPreference: (enabled) => request('PUT', '/api/config/desktop-clipboard', { enabled }, base),
    createShare: (id, options) => request('POST', `/api/sessions/${encodeURIComponent(id)}/shares`, options, base),
    listShares: () => request('GET', '/api/shares', undefined, base),
    revokeShare: (id) => request('DELETE', `/api/shares/${encodeURIComponent(id)}`, undefined, base),
    shareQuestions: (id) => request('GET', `/api/shares/${encodeURIComponent(id)}/asks`, undefined, base),
    connectPeer: (link) => request('POST', '/api/peers/connect', { link }, base, { timeoutMs: 100000 }),
    listPeers: () => request('GET', '/api/peers', undefined, base),
    deletePeer: (id) => request('DELETE', `/api/peers/${encodeURIComponent(id)}`, undefined, base),
    peerAttachmentUrl: (id, attachmentId) => {
      const url = new URL(fullUrl(`/api/peers/${encodeURIComponent(id)}/attachments/${encodeURIComponent(attachmentId)}/blob`, base), window.location.href);
      const token = baseToken(base);
      if (token) url.searchParams.set('token', token);
      return url.href;
    },
    peerMessages: (id, before) => request('GET', `/api/peers/${encodeURIComponent(id)}/messages${before == null ? '' : `?before=${encodeURIComponent(before)}`}`, undefined, base),
    peerSocket: (id) => {
      const url = new URL(fullUrl(`/ws/peers/${encodeURIComponent(id)}`, base), window.location.href);
      url.protocol = url.protocol === 'https:' ? 'wss:' : 'ws:';
      const token = baseToken(base);
      if (token) url.searchParams.set('token', token);
      return new WebSocket(url.href);
    },
    health:           ()             => request('GET',    '/api/health', undefined, base),
    reportSessionOpen: (measurement) => request('POST', '/api/diagnostics/session-open', measurement, base, { timeoutMs: 2000 }),
    // 实时状态卡住 / WS 心跳超时 / 事件游标重置的现场,daemon 记一行 WARN 日志。
    reportTranscriptStall: (report) => request('POST', '/api/diagnostics/transcript-stall', report, base, { timeoutMs: 2000 }),
    // 模型池负载快照(每 30s 轮询展示精确匹配 modelPoolName 的负载)。
    modelPoolStatus:  ()             => request('GET',    '/api/model-pool-status', undefined, base),
    // 控制台 PTY(add-console-dock):loopback-only,daemon 端 16 会话上限(429)。
    createPty:        (opts={})      => request('POST',   '/api/pty', opts, base),
    listPty:          (owner)        => request('GET', `/api/pty${owner == null ? '' : `?owner_id=${encodeURIComponent(owner)}`}`, undefined, base),
    transferPtyOwner: (from, to)     => request('POST', '/api/pty/transfer-owner', { from_owner: from, to_owner: to }, base),
    deletePty:        (id)           => request('DELETE', `/api/pty/${encodeURIComponent(id)}`, undefined, base),
    resizePty:        (id, cols, rows) =>
      request('POST', `/api/pty/${encodeURIComponent(id)}/resize`, { cols, rows }, base),
    setPtyTitle:      (id, title) =>
      request('POST', `/api/pty/${encodeURIComponent(id)}/title`, { title }, base),
    // + 旁 shell 下拉框(控制台 Shell 选择器):列出可用 shell / 持久化默认与 git bash 路径。
    listPtyShells:    ()             => request('GET',    '/api/pty/shells', undefined, base),
    setConsoleShellConfig: (patch={}) => request('PUT',   '/api/console/config', patch, base, { timeoutMs: 60000 }),
    getUsageStats:    (opts={})      => request('GET',    usagePath(opts), undefined, base),
    listWorkspaces:   (options={})   => request(
      'GET', '/api/workspaces', undefined, base, { signal: options.signal },
    ),
    setWorkspaceOrder: (hashes)      => request('PUT', '/api/workspaces/order', { hashes }, base),
    getWorkspaceDraft: (hash = '') => request('GET', workspaceDraftPath(hash), undefined, base),
    setWorkspaceDraft: (hash, draft) => request('PUT', workspaceDraftPath(hash), draft, base, workspaceDraftRequestOptions(draft)),
    clearWorkspaceDraft: (hash, submitted) => request('DELETE', workspaceDraftPath(hash), submitted, base, workspaceDraftRequestOptions(submitted)),
    listLoops:        (options={})   => request('GET',    loopsPath(options), undefined, base),
    listExperts:      (workspace='') => request('GET',    expertsPath(workspace), undefined, base),
    listExpertCapabilities: (workspace='') =>
      request('GET', expertCapabilitiesPath(workspace), undefined, base),
    getExpert:        (id, workspace='') => request('GET', expertsPath(workspace, id), undefined, base),
    createExpert:     (value, workspace='') => request('POST', expertsPath(workspace), value, base),
    updateExpert:     (id, value, workspace='') => request('PUT', expertsPath(workspace, id), value, base),
    deleteExpert:     (id, workspace='') => request('DELETE', expertsPath(workspace, id), undefined, base),
    getLoop:          (id)           => request('GET',    `/api/loops/${encodeURIComponent(id)}`, undefined, base),
    createLoop:       (value)        => request('POST',   '/api/loops', value, base),
    updateLoop:       (id, value)    => request('PUT',    `/api/loops/${encodeURIComponent(id)}`, value, base),
    setLoopEnabled:   (id, enabled)  => request('PUT',    `/api/loops/${encodeURIComponent(id)}/enabled`, { enabled }, base),
    deleteLoop:       (id)           => request('DELETE', `/api/loops/${encodeURIComponent(id)}`, undefined, base),
    runLoopNow:       (id)           => request('POST',   `/api/loops/${encodeURIComponent(id)}/run`, {}, base),
    listLoopRuns:     (id, limit=100) => request('GET',   `/api/loops/${encodeURIComponent(id)}/runs?limit=${encodeURIComponent(String(limit))}`, undefined, base),
    registerWorkspace:(cwd)          => request('POST',   '/api/workspaces', {cwd}, base),
    // 「编辑项目」:名称 / 图标 / 附加文件夹整体保存;移除 = 从项目列表隐藏(不删文件)。
    updateWorkspace:  (hash, profile) => request('PUT',   `/api/workspaces/${encodeURIComponent(hash)}`, profile, base),
    removeWorkspace:  (hash)         => request('DELETE', `/api/workspaces/${encodeURIComponent(hash)}`, undefined, base),
    // 后端弹原生目录选择框并阻塞到用户选完 —— 不能设超时。
    pickWorkspaceFolder:()           => request('POST',   '/api/workspaces/pick-folder', undefined, base,
      { timeoutMs: NO_TIMEOUT }),
    getProjectDefaults:()            => request('GET',    '/api/projects/defaults', undefined, base),
    createProject:(name, parentDir='') => request('POST', '/api/projects', {
      name,
      ...(parentDir ? { parent_dir: parentDir } : {}),
    }, base),
    // webapp 兼容模式(无 webview bridge)的「在资源管理器中打开」回退通路。
    // 仅 desktop 壳启动的 daemon 注册该端点(native_folder_picker_enabled 同款门控)。
    openInExplorer:   (path)         => request('POST',   '/api/open-in-explorer', { path }, base),
    listSessions:     (opts={})      => request('GET',    sessionsPath('/api/sessions', opts), undefined, base),
    listSidebarSessions: (hash, opts={}) => request('GET', sidebarSessionsPath(hash, opts), undefined, base),
    moveSidebarSession: (hash, move, opts={}) => request('POST', sidebarSessionsPath(hash, opts), move, base),
    createSession:    (opts={})      => request('POST',   '/api/sessions', opts, base),
    followUpPrompt: (id, completionKey) => request('POST',
      `/api/sessions/${encodeURIComponent(id)}/follow-up-prompt`, { completion_key: completionKey }, base,
      { timeoutMs: 20000 }),
    listTaskSuggestions: (id, options = {}) => request('GET',
      `/api/sessions/${encodeURIComponent(id)}/suggestions`, undefined, base,
      { signal: options.signal, timeoutMs: 10000 }),
    acceptTaskSuggestion: (id, suggestionId, location) => request('POST',
      `/api/sessions/${encodeURIComponent(id)}/suggestions/${encodeURIComponent(suggestionId)}/accept`, { location }, base),
    dismissTaskSuggestion: (id, suggestionId) => request('POST',
      `/api/sessions/${encodeURIComponent(id)}/suggestions/${encodeURIComponent(suggestionId)}/dismiss`, {}, base),
    resumeSession:    (id)           => request('POST',   `/api/sessions/${encodeURIComponent(id)}/resume`, {}, base),
    listWorkspaceSessions:  (hash, opts={}) => request('GET',  sessionsPath(`/api/workspaces/${encodeURIComponent(hash)}/sessions`, opts), undefined, base)
      .then((data) => {
        if (Number(opts?.limit) > 0) return data;
        if (Array.isArray(data)) return data;
        if (data && Array.isArray(data.sessions)) return data.sessions;
        return [];
      }),
    createWorkspaceSession: (hash, opts={}) => request('POST', `/api/workspaces/${encodeURIComponent(hash)}/sessions`, opts, base),
    resumeWorkspaceSession: (hash, id)    => request('POST', `/api/workspaces/${encodeURIComponent(hash)}/sessions/${encodeURIComponent(id)}/resume`, {}, base),
    getOpencodeImportPreview: (hash) =>
      request('GET', `/api/workspaces/${encodeURIComponent(hash)}/opencode-import`, undefined, base),
    startOpencodeImport: (hash, sessionIds = null) => {
      const body = Array.isArray(sessionIds) ? { session_ids: sessionIds } : {};
      return request('POST', `/api/workspaces/${encodeURIComponent(hash)}/opencode-import`, body, base);
    },
    getOpencodeImportJob: (hash, jobId) =>
      request('GET', `/api/workspaces/${encodeURIComponent(hash)}/opencode-import/${encodeURIComponent(jobId)}`, undefined, base),
    archiveSession:   (id)           => request('PUT',    `/api/sessions/${encodeURIComponent(id)}/archive`, {}, base),
    unarchiveSession: (id)           => request('DELETE', `/api/sessions/${encodeURIComponent(id)}/archive`, undefined, base),
    archiveWorkspaceSession: (hash, id) =>
      request('PUT', `/api/workspaces/${encodeURIComponent(hash)}/sessions/${encodeURIComponent(id)}/archive`, {}, base),
    unarchiveWorkspaceSession: (hash, id) =>
      request('DELETE', `/api/workspaces/${encodeURIComponent(hash)}/sessions/${encodeURIComponent(id)}/archive`, undefined, base),
    purgeArchivedSession: (id) =>
      request('DELETE', `/api/sessions/${encodeURIComponent(id)}?purge=1`, undefined, base),
    purgeArchivedWorkspaceSession: (hash, id) =>
      request('DELETE', `/api/workspaces/${encodeURIComponent(hash)}/sessions/${encodeURIComponent(id)}?purge=1`, undefined, base),
    getPinnedSessions: (hash) =>
      request('GET', `/api/workspaces/${encodeURIComponent(hash)}/pinned-sessions`, undefined, base),
    setPinnedSessions: (hash, sessionIds=[]) =>
      request('PUT', `/api/workspaces/${encodeURIComponent(hash)}/pinned-sessions`, { session_ids: sessionIds }, base),
    getNoWorkspacePinnedSessions: () =>
      request('GET', '/api/no-workspace/pinned-sessions', undefined, base),
    setNoWorkspacePinnedSessions: (sessionIds=[]) =>
      request('PUT', '/api/no-workspace/pinned-sessions', { session_ids: sessionIds }, base),
    getPinnedSessionOrder: () =>
      request('GET', '/api/pinned-sessions/order', undefined, base),
    setPinnedSessionOrder: (items=[]) =>
      request('PUT', '/api/pinned-sessions/order', { items }, base),
    // 侧栏批量操作:action = pin | unpin | archive | unarchive | purge | read | unread,
    // items = [{ session_id, workspace_hash, no_workspace, cursor? }]。一次请求完成,
    // 逐项结果在 results 里;置顶类动作还带回 pinned_scopes / pinned_order。
    batchSessions: (action, items=[]) =>
      request('POST', '/api/session-batch', { action, items }, base),
    destroySession:   (id)           => request('DELETE', `/api/sessions/${encodeURIComponent(id)}`, undefined, base),
    getSessionDraft:  (id, workspaceHash = '') =>
      request('GET', sessionDraftPath(id, workspaceHash), undefined, base),
    setSessionDraft:  (id, text = '', workspaceHash = '', composerContent = null) =>
      request('PUT', sessionDraftPath(id, workspaceHash), {
        text,
        ...(composerContent ? { composer_content: composerContent } : {}),
      }, base),
    setSessionTitle:  (id, title = '', workspaceHash = '') =>
      request('PUT', sessionTitlePath(id, workspaceHash), { title }, base),
    setSessionExpert: (id, expertId, options = {}) => {
      const body = { expert_id: expertId };
      if (options && typeof options === 'object'
          && Object.prototype.hasOwnProperty.call(options, 'draftText')) {
        body.draft_text = String(options.draftText ?? '');
      }
      return request(
        'PUT',
        `/api/sessions/${encodeURIComponent(id)}/expert`,
        body,
        base,
      );
    },
    clearSessionExpert: (id) => request(
      'DELETE',
      `/api/sessions/${encodeURIComponent(id)}/expert`,
      undefined,
      base,
    ),
    clearSessionTodos: (id, workspaceHash = '') =>
      request('DELETE', sessionTodosPath(id, workspaceHash), undefined, base),
    sendInput:        (id, payload)  => {
      const body = payload && typeof payload === 'object' && !Array.isArray(payload)
        ? payload
        : { text: payload };
      const requestOptions = body.worktree?.create
        ? { timeoutMs: WORKTREE_CREATE_TIMEOUT_MS }
        : {};
      // 插件特效只在用户自己发起的回合结束时播放:发送前记下,失败撤销。
      noteUserTurnStarted(id);
      announceUserActivity();
      return request(
        'POST',
        `/api/sessions/${encodeURIComponent(id)}/messages`,
        body,
        base,
        requestOptions,
      ).catch((error) => {
        cancelUserTurn(id);
        throw error;
      });
    },
    // 编辑最后一条用户消息并重发:payload 与 sendInput 相同,另带 expected_user_message_id
    // (和可选的 restore_files)。受理后这条消息及之后的内容已移出对话。
    editLastUserMessage: (id, payload) => {
      noteUserTurnStarted(id);
      announceUserActivity();
      return request('POST', `/api/sessions/${encodeURIComponent(id)}/messages/edit`, payload, base)
        .catch((error) => {
          cancelUserTurn(id);
          throw error;
        });
    },
    retryLastUserMessage: (id, expectedUserMessageId) => {
      announceUserActivity();
      return request(
        'POST',
        `/api/sessions/${encodeURIComponent(id)}/messages/retry`,
        { expected_user_message_id: expectedUserMessageId },
        base,
      );
    },
    steerTurn:        (id, payload)  => {
      announceUserActivity();
      return request(
        'POST',
        `/api/sessions/${encodeURIComponent(id)}/turn/steer`,
        payload && typeof payload === 'object' && !Array.isArray(payload)
          ? payload
          : { text: payload },
        base,
      );
    },
    // 已插进当前回合、模型还没读到的插话:「立即发送」(提成优先回合并打断)与「撤回」。
    // 模型已读到 / 已随回合结束丢弃 → 409 STEER_NOT_PENDING。
    sendSteerNow:     (id, clientMessageId, expectedTurnId) => request(
      'POST', `/api/sessions/${encodeURIComponent(id)}/turn/steer/send-now`,
      { client_message_id: clientMessageId, expected_turn_id: expectedTurnId }, base),
    withdrawSteer:    (id, clientMessageId) => request(
      'POST', `/api/sessions/${encodeURIComponent(id)}/turn/steer/withdraw`,
      { client_message_id: clientMessageId }, base),
    // 整个会话的提问目录(位置 + 摘要),左侧回合圆点用它补上没加载的轮次。
    getSessionTurns: (id) => {
      const workspaceHash = String(base?.workspaceHash || base?.workspace_hash || '').trim();
      return request(
        'GET',
        `/api/sessions/${encodeURIComponent(id)}/turns${workspaceHash ? `?workspace=${encodeURIComponent(workspaceHash)}` : ''}`,
        undefined,
        base,
      );
    },
    // 会话产物(这次对话生成的文档 / 表格 / 图片等文件),摘要面板用。
    sessionOutputs: (id, workspaceHash = '') => request(
      'GET',
      `/api/sessions/${encodeURIComponent(id)}/outputs${workspaceHash ? `?workspace=${encodeURIComponent(workspaceHash)}` : ''}`,
      undefined,
      base,
    ),
    // 后台任务(后台命令 / 后台子代理):列表、输出末尾、停止、把前台工作转到后台。
    listBackgroundTasks: (id) => request(
      'GET', `/api/sessions/${encodeURIComponent(id)}/background-tasks`, undefined, base),
    backgroundTaskOutput: (id, taskId, tail = 16384) => request(
      'GET',
      `/api/sessions/${encodeURIComponent(id)}/background-tasks/${encodeURIComponent(taskId)}/output?tail=${Number(tail) || 16384}`,
      undefined,
      base,
    ),
    stopBackgroundTask: (id, taskId) => request(
      'POST', `/api/sessions/${encodeURIComponent(id)}/background-tasks/${encodeURIComponent(taskId)}/stop`, {}, base),
    moveToBackground: (id) => request(
      'POST', `/api/sessions/${encodeURIComponent(id)}/background`, {}, base),
    interruptTurn:    (id, payload)  => request(
      'POST',
      `/api/sessions/${encodeURIComponent(id)}/turn/interrupt`,
      payload && typeof payload === 'object' && !Array.isArray(payload)
        ? payload
        : { text: payload },
      base,
    ),
    // 提问挂起时的插话:把 request_id 对应的 AskUserQuestion 以「用户改为直接
    // 输入」收掉,文本作为同回合 user 消息紧跟工具结果提交;问题已结束 → 409
    // NO_PENDING_QUESTION(输入未提交,调用方退回普通发送 / 排队)。
    interjectQuestion: (id, payload)  => request(
      'POST',
      `/api/sessions/${encodeURIComponent(id)}/questions/interject`,
      payload && typeof payload === 'object' && !Array.isArray(payload)
        ? payload
        : { text: payload },
      base,
    ),
    uploadSessionAttachment: (id, attachment, options = {}) =>
      request('POST', `/api/sessions/${encodeURIComponent(id)}/attachments`, attachment, base,
        timeoutOptions(options)),
    // 首页(还没有会话)粘贴的大段文本落到工作区草稿附件区,刷新不丢;服务端只接受
    // origin:"pasted_text" 的 snapshot。scope 为 workspace hash 或 __no_workspace__。
    uploadWorkspaceDraftAttachment: (scope, attachment, options = {}) =>
      request('POST', workspaceDraftAttachmentsPath(scope), attachment, base,
        timeoutOptions(options, PASTED_TEXT_UPLOAD_TIMEOUT_MS)),
    // 发送前把工作区草稿附件复制成会话附件(服务端 from_workspace_draft 分支)。
    importWorkspaceDraftAttachment: (id, { workspace, id: attachmentId } = {}, options = {}) =>
      request('POST', `/api/sessions/${encodeURIComponent(id)}/attachments`,
        { from_workspace_draft: { workspace: String(workspace || ''), id: String(attachmentId || '') } },
        base, timeoutOptions(options)),
    // 读取附件正文(粘贴的文本块查看 / 编辑)。url 是 /api/... 路径,走 request()
    // 才能带上远程 Web 的 token 头,不能直接交给浏览器取裸 URL。
    readAttachmentText: (url, options = {}) =>
      request('GET', String(url || ''), undefined, base, {
        ...timeoutOptions(options, PASTED_TEXT_UPLOAD_TIMEOUT_MS),
        responseType: 'text',
      }),
    createSessionAttachmentReference: (id, attachment) =>
      request('POST', `/api/sessions/${encodeURIComponent(id)}/attachments`, attachment, base),
    executeCommand:   (id, command)  => request('POST',   `/api/sessions/${encodeURIComponent(id)}/commands`, command, base),
    // 同步跑一次完整模型往返(SessionRegistry::ask_side_question),按 LLM 计时。
    askSideQuestion:  (id, question) => request('POST',   `/api/sessions/${encodeURIComponent(id)}/side-question`, { question }, base,
      { timeoutMs: LLM_ROUNDTRIP_TIMEOUT_MS }),
    // 侧边对话里用户确认后发到主会话:运行中插入当前回合,空闲开始新一轮。
    sendSideChatToMain: (id, message) => request('POST',
      `/api/sessions/${encodeURIComponent(id)}/side-chat/send`, { message }, base),
    streamSideChat: (id, options) => createSideChatStream({
      ...options,
      sessionId: id,
      origin: baseOrigin(base),
      token: baseToken(base),
    }),
    getMessages:      (id, since=0, workspaceHash='')  => request(
      'GET',
      sessionMessagesPath(id, since, base, workspaceHash),
      undefined,
      base,
    ),
    // 卡住检测的轻量探针:只读 daemon 内存里的 busy / 当前回合 id / 事件游标,不碰磁盘。
    getSessionRuntime: (id) => request(
      'GET',
      `/api/sessions/${encodeURIComponent(id)}/runtime`,
      undefined,
      base,
      { timeoutMs: 5000 },
    ),
    getTrajectory:    (id, options={}) => request(
      'GET',
      sessionTrajectoryPath(id, options, base),
      undefined,
      base,
    ),
    // 后端弹原生“另存为”框等待用户选择文件名/位置,不设超时。
    exportSession:    (id, workspaceHash = '') => request(
      'POST',
      `/api/sessions/${encodeURIComponent(id)}/export-markdown`,
      { workspace_hash: workspaceHash || '' },
      base,
      { timeoutMs: NO_TIMEOUT },
    ),
    listSkills:       (workspaceHash = '') => request('GET',
      '/api/skills' + (workspaceHash ? '?workspace=' + encodeURIComponent(workspaceHash) : ''),
      undefined, base),
    getSkillRoot:     (workspaceHash = '') => request('GET',
      '/api/skills/root' + (workspaceHash ? '?workspace=' + encodeURIComponent(workspaceHash) : ''),
      undefined, base),
    listCommands:     (workspaceHash) => {
      const query = workspaceHash === undefined
        ? ''
        : '?workspace=' + encodeURIComponent(workspaceHash ?? '');
      return request('GET', '/api/commands' + query, undefined, base);
    },
    setSkillEnabled:  (name, en, workspaceHash = '') => request('PUT',
      `/api/skills/${encodeURIComponent(name)}` + (workspaceHash ? '?workspace=' + encodeURIComponent(workspaceHash) : ''),
      {enabled: en}, base),
    getSkillBody:     (name)         => request('GET',    `/api/skills/${encodeURIComponent(name)}/body`, undefined, base),
    getSkillScanPaths: ()            => request('GET', '/api/config/skill-paths', undefined, base),
    setSkillScanPaths: (paths)       => request('PUT', '/api/config/skill-paths', { paths }, base),
    getMcp:           (workspace = '') => request('GET', '/api/mcp' + mcpScopeQuery(workspace), undefined, base),
    getMcpSchema:     () => request('GET', '/api/mcp/schema', undefined, base),
    putMcp:           (cfg, workspace = '') => request('PUT', '/api/mcp' + mcpScopeQuery(workspace), cfg, base),
    reloadMcp:        (workspace = '') => request('POST', '/api/mcp/reload' + mcpScopeQuery(workspace), undefined, base),
    toggleMcpServer:  (name, enabled, workspace = '') => request('POST', '/api/mcp/toggle' + mcpScopeQuery(workspace), {name, enabled}, base),
    listHooks:        ()             => request('GET',    '/api/hooks', undefined, base),
    refreshHooks:     ()             => request('POST',   '/api/hooks/refresh', undefined, base),
    trustHook:        (id)           => request('POST',   `/api/hooks/${encodeURIComponent(id)}/trust`, undefined, base),
    disableHook:      (id)           => request('POST',   `/api/hooks/${encodeURIComponent(id)}/disable`, undefined, base),
    enableHook:       (id)           => request('POST',   `/api/hooks/${encodeURIComponent(id)}/enable`, undefined, base),
    listModels:       (session = false) => request('GET', session ? '/api/models?session_models=1' : '/api/models', undefined, base),
    desktopAccount:   (action) => request('POST', '/api/desktop/account/' + action, {}, base, { timeoutMs: 35000 }),
    refreshModelReasoning: ()        => request('POST',   '/api/models/reasoning/refresh', {}, base),
    reorderModels:    (names)        => request('POST',   '/api/config/model-order', { names }, base),
    testModel: (draft, options = {}) => request('POST', '/api/models/test', draft, base,
      { timeoutMs: 35000, signal: options.signal }),
    probeModels:      (draft)        => request('POST',   '/api/models/probe', draft, base),
    getModelProbeCache: (draft)      => request('POST',   '/api/models/probe/cache', draft, base),
    getModelCatalog:  ()             => request('GET',    '/api/models/catalog', undefined, base),
    queryModelCatalog: (providerId, query = '', limit = 50) => {
      const normalizedLimit = Number.isFinite(Number(limit))
        ? Math.max(1, Math.min(100, Math.trunc(Number(limit))))
        : 50;
      const params = new URLSearchParams();
      const normalizedQuery = String(query || '').trim();
      if (normalizedQuery) params.set('q', normalizedQuery);
      params.set('limit', String(normalizedLimit));
      return request(
        'GET',
        `/api/models/catalog/${encodeURIComponent(providerId)}?${params.toString()}`,
        undefined,
        base,
      );
    },
    refreshModelCatalog: ()          => request('POST',   '/api/models/catalog/refresh', {}, base),
    getDesktopOffice: ({sessionId = '', workspaceHash = ''} = {}, {signal} = {}) => {
      const query = new URLSearchParams({session: sessionId, workspace: workspaceHash});
      return request('GET', `/api/desktop-office?${query}`, undefined, base, {signal});
    },
    getSessionModel:  (sid, workspaceHash = '', {signal} = {}) => {
      const qs = workspaceHash ? `?workspace=${encodeURIComponent(workspaceHash)}` : '';
      return request('GET', `/api/sessions/${encodeURIComponent(sid)}/model${qs}`, undefined, base, {signal});
    },
    reloadSessionModel: (sid)       => request('POST',   `/api/sessions/${encodeURIComponent(sid)}/model/reload`, undefined, base),
    setSessionReasoning: (sid, effort) => request('POST', `/api/sessions/${encodeURIComponent(sid)}/reasoning`, { effort }, base),
    switchModel:      (sid, name)    => request('POST',   `/api/sessions/${encodeURIComponent(sid)}/model`, {name}, base),
    getSessionPermissionMode: (sid, workspaceHash = '') => {
      const qs = workspaceHash ? `?workspace=${encodeURIComponent(workspaceHash)}` : '';
      return request('GET', `/api/sessions/${encodeURIComponent(sid)}/permissions${qs}`, undefined, base);
    },
    setSessionPermissionMode: (sid, mode) => request('PUT', `/api/sessions/${encodeURIComponent(sid)}/permissions`, {mode}, base),
    getDefaultPermissionMode: ()     => request('GET',    '/api/config/default-permission-mode', undefined, base),
    setDefaultPermissionMode: (mode) => request('PUT',    '/api/config/default-permission-mode', {mode}, base),
    getDesktopNotifications: ()      => request('GET',    '/api/config/desktop-notifications', undefined, base),
    getDesktopMultiInstance: ()      => request('GET',    '/api/config/desktop-multi-instance', undefined, base),
    setDesktopMultiInstance: (enabled) => request('PUT', '/api/config/desktop-multi-instance', {enabled: !!enabled}, base),
    getToolPreamble:  ()             => request('GET',    '/api/config/tool-preamble', undefined, base),
    setToolPreamble:  (patch)        => request('PUT',    '/api/config/tool-preamble', patch, base),
    getImageCompression: ()          => request('GET',    '/api/config/image-compression', undefined, base),
    setImageCompression: (patch)     => request('PUT',    '/api/config/image-compression', patch, base),
    getVisionSubagent: ()            => request('GET',    '/api/config/vision-subagent', undefined, base),
    setVisionSubagent: (patch)       => request('PUT',    '/api/config/vision-subagent', patch, base),
    getNetworkSettings:  ()          => request('GET',    '/api/config/network', undefined, base),
    setNetworkSettings:  (patch)     => request('PUT',    '/api/config/network', patch, base),
    getProxyAuth:        ()          => request('GET',    '/api/network/proxy-auth', undefined, base),
    // 保存后 daemon 会经代理发一次验证请求,最长约 8 秒。
    submitProxyAuth:     (body)      => request('POST',   '/api/network/proxy-auth', body, base, { timeoutMs: 20000 }),
    dismissProxyAuth:    (proxy)     => request('POST',   '/api/network/proxy-auth/dismiss', { proxy }, base),
    getInlineVisuals:    ()          => request('GET',    '/api/config/inline-visuals', undefined, base),
    setInlineVisuals:    (patch)     => request('PUT',    '/api/config/inline-visuals', patch, base),
    setDesktopNotifications: (enabled) => request('PUT',  '/api/config/desktop-notifications', {enabled: !!enabled}, base),
    getRemoteWeb:     ()             => request('GET',    '/api/config/remote-web', undefined, base),
    setRemoteWeb:     (enabled)      => request('PUT',    '/api/config/remote-web', {enabled: !!enabled}, base),
    addModel:         (draft)        => request('POST',   '/api/models', draft, base),
    updateModel:      (name, draft)  => request('PUT',    `/api/models/${encodeURIComponent(name)}`, draft, base),
    removeModel:      (name)         => request('DELETE', `/api/models/${encodeURIComponent(name)}`, undefined, base),
    setDefaultModel:  (name)         => request('POST',   '/api/config/default-model', {name}, base),
    getDefaultModel:  ()             => request('GET',    '/api/config/default-model', undefined, base),
    // 首页选了登录账号的模型(不改默认模型)时记下这次选择;切换会话模型、设默认模型由 daemon 自己记。
    rememberSelectedModel: (name)    => request('PUT',    '/api/config/last-selected-model', {name}, base),
    getCopilotAuth:   ()             => request('GET',    '/api/copilot/auth', undefined, base),
    startCopilotAuth: ()             => request('POST',   '/api/copilot/auth/device', {}, base),
    pollCopilotAuth:  (deviceCode)   => request('POST',   '/api/copilot/auth/device/poll', { device_code: deviceCode }, base),
    logoutCopilot:    ()             => request('DELETE', '/api/copilot/auth', undefined, base),
    getGrokAuth:      ()             => request('GET',    '/api/grok/auth', undefined, base),
    startGrokAuth:    ()             => request('POST',   '/api/grok/auth/device', {}, base),
    pollGrokAuth:     (deviceCode)   => request('POST',   '/api/grok/auth/device/poll', { device_code: deviceCode }, base),
    logoutGrok:       ()             => request('DELETE', '/api/grok/auth', undefined, base),
    getUiPreferences: ()             => request('GET',    '/api/config/ui-preferences', undefined, base),
    getThemes: (refresh = false) => request('GET', `/api/themes${refresh ? '?refresh=1' : ''}`, undefined, base),
    readWorkshopThumbnail: (key) => request('GET', `/api/themes/workshop/${encodeURIComponent(key)}/thumbnail`, undefined, base, { responseType: 'blob' }),
    claimStartupTheme: () => request('POST', '/api/themes/first-run', {}, base),
    // 节日主题:领取(每台电脑一次)、看有没有还没做的选择、选好了(lib/seasonalTheme.js)。
    claimSeasonalTheme: (id) => request('POST', `/api/themes/${encodeURIComponent(id)}/startup-claim`, {}, base),
    readSeasonalTheme: (id) => request('GET', `/api/themes/${encodeURIComponent(id)}/startup-claim`, undefined, base),
    settleSeasonalTheme: (id) => request('DELETE', `/api/themes/${encodeURIComponent(id)}/startup-claim`, undefined, base),
    getTheme: (id) => request('GET', `/api/themes/${encodeURIComponent(id)}`, undefined, base),
    getThemeJob: () => request('GET', '/api/themes/job', undefined, base),
    installTheme: (id, consent) => request('POST', `/api/themes/${encodeURIComponent(id)}/install`, consent, base),
    previewThemeImport: (file, options = {}) => request('POST', '/api/themes/import/preview', file, base, { rawBody: true, signal: options.signal }),
    importTheme: (file, digest) => request('POST', `/api/themes/import?sha256=${encodeURIComponent(digest)}`, file, base, { rawBody: true }),
    cancelThemeInstall: () => request('POST', '/api/themes/job/cancel', {}, base),
    readThemeImage: (id, kind, version = '') => request('GET', `/api/themes/${encodeURIComponent(id)}/images/${encodeURIComponent(kind)}${version ? `?version=${encodeURIComponent(version)}` : ''}`, undefined, base, { responseType: 'blob' }),
    readThemeSound: (id, name, version = '') => request('GET', `/api/themes/${encodeURIComponent(id)}/sounds/${encodeURIComponent(name)}${version ? `?version=${encodeURIComponent(version)}` : ''}`, undefined, base, { responseType: 'blob' }),
    exportTheme: (id, { native_save = false } = {}) => request('POST', `/api/themes/${encodeURIComponent(id)}/export`, { native_save }, base, { timeoutMs: native_save ? NO_TIMEOUT : DEFAULT_REQUEST_TIMEOUT_MS }),
    getThemeExport: (jobId) => request('GET', `/api/themes/exports/${encodeURIComponent(jobId)}`, undefined, base),
    cancelThemeExport: (jobId) => request('POST', `/api/themes/exports/${encodeURIComponent(jobId)}/cancel`, {}, base),
    readThemeExport: (jobId, options = {}) => request('GET', `/api/themes/exports/${encodeURIComponent(jobId)}/download`, undefined, base, { responseType: 'blob', signal: options.signal }),
    deleteTheme: (id) => request('DELETE', `/api/themes/${encodeURIComponent(id)}`, undefined, base),
    setUiPreferences: (prefs)        => request('PUT',    '/api/config/ui-preferences', prefs, base),
    // 设置 > 外观 > 首页的背景 / 图标图片(lib/homeAppearance.js);kind = background | icon。
    getHomeAppearance: () => request('GET', '/api/config/home-appearance', undefined, base),
    readHomeAppearanceImage: (kind, version = '') => request('GET', `/api/config/home-appearance/${encodeURIComponent(kind)}${version ? `?version=${encodeURIComponent(version)}` : ''}`, undefined, base, { responseType: 'blob' }),
    uploadHomeAppearanceImage: (kind, file) => request('PUT', `/api/config/home-appearance/${encodeURIComponent(kind)}`, file, base, { rawBody: true, contentType: file?.type || 'application/octet-stream' }),
    deleteHomeAppearanceImage: (kind) => request('DELETE', `/api/config/home-appearance/${encodeURIComponent(kind)}`, undefined, base),
    getUiLocale: ()                  => request('GET',    '/api/config/ui-locale', undefined, base),
    setUiLocale: (locale)            => request('PUT',    '/api/config/ui-locale', { locale }, base),
    getDesktopOnboarding: ()         => request('GET',    '/api/ui/onboarding/desktop', undefined, base),
    getSidebarExtensions: () => request('GET', '/api/ui/desktop/sidebar-extensions', undefined, base),
    setSidebarExtensions: (prefs, { ifAbsent = false } = {}) => request(
      'PUT', '/api/ui/desktop/sidebar-extensions' + (ifAbsent ? '?if_absent=1' : ''), prefs, base, { keepalive: true }),
    getSidebarSort: () => request('GET', '/api/ui/desktop/sidebar-sort', undefined, base),
    getShortcutPreferences: () => request('GET', '/api/ui/desktop/shortcuts', undefined, base),
    setShortcutPreferences: (prefs, { ifAbsent = false } = {}) => request(
      'PUT', '/api/ui/desktop/shortcuts' + (ifAbsent ? '?if_absent=1' : ''), prefs, base, { keepalive: true }),
    setSidebarSort: (prefs, { ifAbsent = false } = {}) => request(
      'PUT', '/api/ui/desktop/sidebar-sort' + (ifAbsent ? '?if_absent=1' : ''), prefs, base, { keepalive: true }),
    dismissDesktopOnboarding: ()     => request('POST',   '/api/ui/onboarding/desktop/dismiss', undefined, base),
    getConfigRecoveryNotice: ()      => request('GET',    '/api/config/recovery-notice', undefined, base),
    acknowledgeConfigRecoveryNotice: () => request(
      'POST', '/api/config/recovery-notice/acknowledge', undefined, base),
    getCustomInstructions: ()        => request('GET',    '/api/config/custom-instructions', undefined, base),
    setCustomInstructions: (cfg)     => request('PUT',    '/api/config/custom-instructions', cfg, base),
    // 设置 > 个性化 > 记忆(openspec unify-memory-system)。设置 PUT 是 PATCH 语义;
    // 条目路径与 workspace 参数统一由 lib/memorySettings.js 拼接(全局条目不带工作区)。
    getMemorySettings: ()            => request('GET',    '/api/config/memory', undefined, base),
    setMemorySettings: (patch)       => request('PUT',    '/api/config/memory', patch, base),
    getMemoryOverview: (workspaceHash = '') =>
      request('GET', memoryOverviewPath(workspaceHash), undefined, base),
    getMemoryEntry: (scope, name, workspaceHash = '') =>
      request('GET', memoryEntryPath(scope, name, workspaceHash), undefined, base),
    updateMemoryEntry: (scope, name, edit, workspaceHash = '') =>
      request('PUT', memoryEntryPath(scope, name, workspaceHash), edit, base),
    deleteMemoryEntry: (scope, name, workspaceHash = '') =>
      request('DELETE', memoryEntryPath(scope, name, workspaceHash), undefined, base),
    resetMemoryScope: (scope, workspaceHash = '') =>
      request('POST', '/api/memory/reset', memoryResetBody(scope, workspaceHash), base),
    getConnectors: ()                => request('GET',    '/api/config/connectors', undefined, base),
    getImageGeneration: ()           => request('GET', '/api/config/image-generation', undefined, base),
    getSpeechRecognition: () => request('GET', '/api/config/speech-recognition', undefined, base),
    getSpeechAvailability: () => request('GET', '/api/speech-recognition', undefined, base),
    setSpeechRecognition: (config) => request('PUT', '/api/config/speech-recognition', config, base, { keepalive: true }),
    testSpeechRecognition: (config) => request('POST', '/api/config/speech-recognition/test', config, base, { timeoutMs: 35000 }),
    transcribeSpeech: (id, audio, options = {}) => request('POST', '/api/speech-recognition/transcriptions/' + encodeURIComponent(id),
      audio, base, { ...options, rawBody: true, contentType: 'audio/wav' }),
    cancelSpeech: (id) => request('DELETE', '/api/speech-recognition/transcriptions/' + encodeURIComponent(id), undefined, base, { timeoutMs: 5000 }),
    getComputerUse: ()               => request('GET', '/api/config/computer-use', undefined, base),
    setComputerUse: (config)         => request('PUT', '/api/config/computer-use', config, base, { keepalive: true }),
    requestComputerUsePermission: (permission) => request('POST', '/api/config/computer-use/permissions', { permission }, base),
    // iOS 模拟器(仅 macOS 可用;其它平台 status 报 supported:false)。refresh=1 会重新
    // 发现 Xcode(含 Spotlight,约 3 秒);启动设备可能要几十秒。
    getIosSimulatorStatus: (options = {}) => request('GET',
      `/api/ios-simulator/status${options.refresh ? '?refresh=1' : ''}`, undefined, base),
    setIosSimulatorConfig: (patch) => request('PUT', '/api/config/ios-simulator', patch, base),
    inspectIosSimulatorXcode: (path) => request('POST', '/api/ios-simulator/xcode/inspect', { path }, base),
    listIosSimulatorDevices: (sessionId = '') => request('GET',
      `/api/ios-simulator/devices${sessionId ? `?session=${encodeURIComponent(sessionId)}` : ''}`, undefined, base),
    iosSimulatorDeviceAction: (udid, action, body = {}) => request('POST',
      `/api/ios-simulator/devices/${encodeURIComponent(udid)}/${encodeURIComponent(action)}`, body, base,
      { timeoutMs: action === 'consent' ? undefined : 180000 }),
    iosSimulatorScreenshot: (udid) => request('GET',
      `/api/ios-simulator/devices/${encodeURIComponent(udid)}/screenshot`, undefined, base,
      { responseType: 'blob', timeoutMs: 45000 }),
    getHomeIntentPrompts: (opts = {}) => request('GET', '/api/home/intent-prompts', undefined, base, opts),
    getWeather: (opts = {}) => request('GET', '/api/weather', undefined, base, { timeoutMs: 20000, ...opts }),
    // 服务端:找会话最多 30 秒 + 模型调用单独 60 秒。
    refreshHomeIntentPrompts: (force = false, opts = {}) => request('POST', '/api/home/intent-prompts', { force }, base, { timeoutMs: 110000, ...opts }),
    getSummaryGeneration: ()         => request('GET', '/api/config/summary-generation', undefined, base),
    setSummaryGeneration: (config)   => request('PUT', '/api/config/summary-generation', config, base, { keepalive: true }),
    // 自动模式的裁决模型:{model_name},空串 = 跟随会话当前模型。
    getAutoReview: ()                => request('GET', '/api/config/auto-review', undefined, base),
    setAutoReview: (config)          => request('PUT', '/api/config/auto-review', config, base, { keepalive: true }),
    setImageGeneration: (config)     => request('PUT', '/api/config/image-generation', config, base, { keepalive: true }),
    testImageGeneration: (config)    => request('POST', '/api/config/image-generation/test',
      { config, confirm_cost: true }, base, { timeoutMs: 615000 }),
    getToolRewrites: ()              => request('GET', '/api/config/tool-rewrites', undefined, base),
    setToolRewrites: (settings)      => request('PUT', '/api/config/tool-rewrites', settings, base, { keepalive: true }),
    // Agent Browser 新标签页「推荐」(常访问网站):访问由 App 级记录器上报。
    getAgentBrowserTopSites: (limit = 4) => request('GET',
      `/api/agent-browser/top-sites?limit=${encodeURIComponent(limit)}`, undefined, base),
    getAgentBrowserHistorySuggestions: (query, { signal } = {}) => request('POST',
      '/api/agent-browser/history/suggestions', { query }, base, { signal }),
    recordAgentBrowserVisit: (visit) => request('POST', '/api/agent-browser/visits', visit, base),
    dismissAgentBrowserTopSite: (url) => request('POST', '/api/agent-browser/top-sites/dismiss', { url }, base),
    restoreAgentBrowserTopSite: (url) => request('POST', '/api/agent-browser/top-sites/restore', { url }, base),
    // 安全中心(Settings > 编码 > 安全中心,openspec add-security-center)。
    getSandboxSettings: ()           => request('GET', '/api/config/sandbox', undefined, base),
    setSandboxSettings: (settings)   => request('PUT', '/api/config/sandbox', settings, base),
    getExecRules: ()                 => request('GET', '/api/security/exec-rules', undefined, base),
    setExecRules: (payload)          => request('PUT', '/api/security/exec-rules', payload, base),
    listAudit: (query = '')          => request('GET', '/api/security/audit' + query, undefined, base),
    auditSummary: ()                 => request('GET', '/api/security/audit/summary', undefined, base),
    exportAudit: (query = '')        => request('GET', '/api/security/audit/export' + query, undefined, base),
    clearAudit: ()                   => request('DELETE', '/api/security/audit', undefined, base),
    setConnectors: (cfg)             => request('PUT',    '/api/config/connectors', cfg, base),
    // 插件(Settings > 集成 > 插件)。workspace 是工作区 hash:带上时按该工作区的分层报告启用状态。
    listPlugins: (workspace = '')    => request('GET', '/api/plugins' + mcpScopeQuery(workspace), undefined, base),
    getPlugin: (name, workspace = '') =>
      request('GET', `/api/plugins/${encodeURIComponent(name)}${mcpScopeQuery(workspace)}`, undefined, base),
    updatePlugin: (name, patch, workspace = '') =>
      request('PUT', `/api/plugins/${encodeURIComponent(name)}${mcpScopeQuery(workspace)}`, patch, base),
    uninstallPlugin: (name, purge = false) =>
      request('DELETE', `/api/plugins/${encodeURIComponent(name)}${purge ? '?purge=1' : ''}`, undefined, base),
    readPluginIcon: (name, version) =>
      request('GET', `/api/plugins/${encodeURIComponent(name)}/icon?v=${encodeURIComponent(version)}`, undefined, base,
        { responseType: 'blob' }),
    inspectPlugin: (path)            => request('POST', '/api/plugins/inspect', { path }, base, { timeoutMs: 120000 }),
    installPlugin: (path, options = {}) =>
      request('POST', '/api/plugins/install', { path, ...options }, base, { timeoutMs: 300000 }),
    getPluginCatalog: (refresh = false) =>
      request('GET', `/api/plugins/catalog${refresh ? '?refresh=1' : ''}`, undefined, base, { timeoutMs: 30000 }),
    readCatalogPluginIcon: (key) =>
      request('GET', `/api/plugins/catalog/${encodeURIComponent(key)}/icon`, undefined, base, { responseType: 'blob' }),
    getPluginNews: ()                => request('GET', '/api/plugins/catalog/news', undefined, base),
    markPluginNewsSeen: (names)      => request('POST', '/api/plugins/catalog/news/seen', { names }, base),
    installCatalogPlugin: (key) =>
      request('POST', `/api/plugins/catalog/${encodeURIComponent(key)}/install`, {}, base, { timeoutMs: 300000 }),
    trustPluginHooks: (name) =>
      request('POST', `/api/plugins/${encodeURIComponent(name)}/trust-hooks`, {}, base),
    // 设置页按钮:body = { runId, args, trust }。command 动作没确认过时 409 ACTION_NEEDS_TRUST。
    runPluginAction: (name, id, body = {}) =>
      request('POST', `/api/plugins/${encodeURIComponent(name)}/actions/${encodeURIComponent(id)}`, body, base,
        { timeoutMs: 130000 }),
    stopPluginAction: (name, id) =>
      request('POST', `/api/plugins/${encodeURIComponent(name)}/actions/${encodeURIComponent(id)}/stop`, {}, base),
    // page 动作的页面源码(纯文本),前端放进隔离框。
    getPluginPage: (name, id) =>
      request('GET', `/api/plugins/${encodeURIComponent(name)}/pages/${encodeURIComponent(id)}`, undefined, base,
        { responseType: 'text' }),
    listClaudePlugins: ()            => request('GET', '/api/plugins/claude', undefined, base),
    importClaudePlugins: (ids, options = {}) =>
      request('POST', '/api/plugins/claude/import', { ids, ...options }, base, { timeoutMs: 300000 }),
    // scope = { session, workspace }:服务端按会话自己的目录分层,会话不在内存时看工作区。
    listPluginEffects: (scope = {}) =>
      request('GET', '/api/plugins/effects' + pluginEffectQuery(scope), undefined, base),
    getPluginEffectPage: (plugin, effect, scope = {}) => request(
      'GET',
      `/api/plugins/${encodeURIComponent(plugin)}/effects/${encodeURIComponent(effect)}${pluginEffectQuery(scope)}`,
      undefined,
      base,
      { responseType: 'text' },
    ),
    // 设置 > 迁移:从 Claude Code / Codex / OpenCode 搬过来。只接受本机直连。
    getMigrationSources: ()          => request('GET', '/api/migration/sources', undefined, base),
    scanMigrationSource: (source, { refresh = false } = {}) =>
      request('GET', `/api/migration/sources/${encodeURIComponent(source)}${refresh ? '?refresh=1' : ''}`,
        undefined, base, { timeoutMs: 120000 }),
    runMigration: (source, itemIds) =>
      request('POST', `/api/migration/sources/${encodeURIComponent(source)}/run`, { item_ids: itemIds }, base,
        { timeoutMs: 120000 }),
    getMigrationJob: (jobId)         => request('GET', `/api/migration/jobs/${encodeURIComponent(jobId)}`, undefined, base),
    // 消息通道(Settings > 集成 > 消息通道,openspec add-desktop-im-channels)。只接受本机直连。
    getChannels: ()                  => request('GET', '/api/channels', undefined, base),
    // 所有通道共用的设置({ verbose }),与 IM 里的 /verbose 是同一份。
    setChannelsSettings: (settings)  => request('PUT', '/api/channels/settings', settings, base),
    setChannelEnabled: (platform, enabled) =>
      request('POST', `/api/channels/${encodeURIComponent(platform)}/enabled`, { enabled }, base),
    // 保存前联网校验(QQ 换取令牌 / Telegram getMe),给足时间。
    setChannelCredentials: (platform, credentials) =>
      request('PUT', `/api/channels/${encodeURIComponent(platform)}/credentials`, credentials, base,
        { timeoutMs: 45000 }),
    startChannelBind: (platform)     =>
      request('POST', `/api/channels/${encodeURIComponent(platform)}/bind`, {}, base),
    cancelChannelBind: (platform)    =>
      request('DELETE', `/api/channels/${encodeURIComponent(platform)}/bind`, undefined, base),
    createChannelOwnerLink: (platform) =>
      request('POST', `/api/channels/${encodeURIComponent(platform)}/owner-link`, {}, base),
    // 把该平台机主的私聊换到这个会话(会话右键菜单「消息通道」)。
    switchChannelSession: (platform, sessionId, workspaceHash = '') =>
      request('POST', channelSessionPath(platform, sessionId)
        + (workspaceHash && workspaceHash !== '__local__' ? `?workspace=${encodeURIComponent(workspaceHash)}` : ''),
      {}, base),
    unbindChannelSession: (platform, sessionId) =>
      request('DELETE', channelSessionPath(platform, sessionId), undefined, base),
    removeTelegramWebhook: ()        => request('POST', '/api/channels/telegram/remove-webhook', {}, base),
    decideChannelRequest: (platform, id, approve) =>
      request('POST', `/api/channels/${encodeURIComponent(platform)}/requests/${encodeURIComponent(id)}/`
        + (approve ? 'approve' : 'reject'), {}, base),
    revokeChannelAccess: (platform, principal) =>
      request('DELETE', `/api/channels/${encodeURIComponent(platform)}/access/${encodeURIComponent(principal)}`,
        undefined, base),
    // 外部平台插件(openspec add-channel-platform-plugins):群聊代答设置与插件登录。
    setChannelSettings: (platform, settings) =>
      request('PUT', `/api/channels/${encodeURIComponent(platform)}/settings`, settings, base),
    loginChannel: (platform) =>
      request('POST', `/api/channels/${encodeURIComponent(platform)}/login`, {}, base, { timeoutMs: 130000 }),
    getUpgradeConfig: ()             => request('GET',    '/api/config/upgrade', undefined, base),
    setUpgradeConfig: (cfg)          => request('PUT',    '/api/config/upgrade', cfg, base),
    getToolchainConfig: () => request('GET', '/api/config/toolchains', undefined, base),
    setToolchainConfig: (patch) => request('PUT', '/api/config/toolchains', patch, base),
    detectToolchains: () => request('POST', '/api/config/toolchains/detect', undefined, base),
    getTerminalConfig: () => request('GET', '/api/console/config', undefined, base),
    detectTerminal: () => request('POST', '/api/console/config/detect', undefined, base, { timeoutMs: 60000 }),
    getDataDirectory: () => request('GET', '/api/config/data-dir', undefined, base),
    migrateDataDirectory: (target) => request('POST', '/api/config/data-dir/migrate', { target }, base),
    getDataDirectoryMigration: () => request('GET', '/api/config/data-dir/migration', undefined, base),
    cleanupDataDirectory: (action) => request('POST', '/api/config/data-dir/cleanup', { action }, base, { timeoutMs: NO_TIMEOUT }),
    pickSettingsFolder: () => request('POST', '/api/dialog/pick-folder', undefined, base, { timeoutMs: NO_TIMEOUT }),
    pickSettingsFile: () => request('POST', '/api/dialog/pick-file', undefined, base, { timeoutMs: NO_TIMEOUT }),
    getUpdateStatus: ()              => request('GET',    '/api/update/status', undefined, base,
      { timeoutMs: NO_TIMEOUT }),
    startUpdate: (options)           => request('POST',   '/api/update/start', options, base,
      { timeoutMs: NO_TIMEOUT }),
    getLatestUpdateJob: ()           => request('GET',    '/api/update/job', undefined, base),
    getUpdateJob: (jobId)            => request('GET',    `/api/update/jobs/${encodeURIComponent(jobId)}`, undefined, base),
    cancelUpdate: (jobId)            => request('POST',   `/api/update/jobs/${encodeURIComponent(jobId)}/cancel`, undefined, base),
    listDesktopFeedbackSessions: (limit=20) => request('GET', desktopFeedbackSessionsPath(limit), undefined, base),
    submitDesktopFeedback: (payload={}) => request('POST', '/api/feedback/desktop', payload, base),
    // git 感知(add-git-context / add-webui-git-session-pill /
    // redesign-sidepanel-git-changes)。失败(4xx/5xx)抛 ApiError,
    // 调用方经 .status/.body 分派(如 checkout 的 409 dirty 往返)。
    gitInfo:          (cwd)          => request('GET',    `/api/git/info?cwd=${encodeURIComponent(cwd)}`, undefined, base),
    gitCheckout:      (cwd, branch, stash=false) =>
      request('POST', '/api/git/checkout', { cwd, branch, stash }, base),
    gitChanges:       (cwd, gitBase) => request('GET',    `/api/git/changes?cwd=${encodeURIComponent(cwd)}&base=${encodeURIComponent(gitBase)}`, undefined, base),
    gitFileDiff:      (cwd, path, gitBase) =>
      request('GET', `/api/git/diff?cwd=${encodeURIComponent(cwd)}&path=${encodeURIComponent(path)}&base=${encodeURIComponent(gitBase)}`, undefined, base),
    lspStatus:        (cwd)          => request('GET',    `/api/lsp/status?cwd=${encodeURIComponent(cwd)}`, undefined, base),
    getHistory:       (cwd, max=100) => request('GET',    `/api/history?cwd=${encodeURIComponent(cwd)}&max=${max}`, undefined, base),
    appendHistory:    (text)         => request('POST',   '/api/history', {text}, base),
    // position 说明点的是哪一条(lib/sessionFork.js::forkMessagePosition),id 唯一时为 null。
    forkSession:      (sid, atMessageId, title, position = null) =>
      request('POST', `/api/sessions/${encodeURIComponent(sid)}/fork`,
              { at_message_id: atMessageId, title: title || '', ...(position ? { position } : {}) }, base),
    // 复制整个会话(「在分叉会话中发送」):回合进行中也可以,还没结果的工具调用不带过去。
    forkWholeSession: (sid) =>
      request('POST', `/api/sessions/${encodeURIComponent(sid)}/fork`, { whole: true }, base),
    restoreSessionCheckpoint: (sid, atMessageId) =>
      request('POST',
        `/api/sessions/${encodeURIComponent(sid)}/file-checkpoints/${encodeURIComponent(atMessageId)}/restore`,
        {},
        base),

    // SearchPalette 和 @ 会话引用的全局 session 数据源。会话由 global
    // catalog 提供;可见 workspace 列表只用于 SearchPalette 的「项目」分栏。
    // 两个请求并行,任一失败都保留另一份结果。
    listGlobalSessions: (options = {}) => request(
      'GET', sessionCatalogSearchPath(options), undefined, base,
      { signal: options.signal },
    ),
    listAllWorkspaceSessions: (options = {}) => mergeGlobalSessionsAndWorkspaces({
      listGlobalSessions: () => request(
        'GET', sessionCatalogSearchPath(options), undefined, base,
        { signal: options.signal },
      ),
      listWorkspaces: () => request(
        'GET', '/api/workspaces', undefined, base,
        { signal: options.signal },
      ),
    }),
    listAllArchivedSessions: () => mergeAllWorkspaceSessions({
      listWorkspaces: () => request('GET', '/api/workspaces', undefined, base),
      listSessions: (hash) => request('GET',
        `/api/workspaces/${encodeURIComponent(hash)}/sessions?archived=1`, undefined, base),
      listNoWorkspaceSessions: () => request('GET', '/api/sessions?archived=1&scope=no-workspace', undefined, base),
    }),
    searchSessionUserMessages: (query, limit = 50, options = {}) =>
      request(
        'GET', sessionUserMessageSearchPath(query, limit, options), undefined, base,
        { signal: options.signal },
      ),
    cancelSessionSearch: (requestId) => request(
      'POST',
      `/api/session-search/requests/${encodeURIComponent(String(requestId || ''))}/cancel`,
      undefined,
      base,
      { keepalive: true },
    ),

    // SidePanel "文件" tab — 列指定目录的直接子项(不递归)。
    // path='' 列 cwd 根本身。showHidden=true 透出 dot 文件,但 noise 黑名单
    // (.git/node_modules/dist/build/__pycache__/.venv/venv/target/.next/.cache)
    // 始终过滤,不受 showHidden 影响。
    // Web 路径选择器(add-web-path-picker):浏览 daemon 所在机器的文件系统。已鉴权即可,
    // 不受 /api/files 的 workspace 白名单限制;list 只做词法归一,junction 不解析。
    fsRoots: () => request('GET', '/api/fs/roots', undefined, base),
    fsList: (path, { showHidden = false } = {}) => request(
      'GET',
      `/api/fs/list?path=${encodeURIComponent(path || '')}${showHidden ? '&show_hidden=1' : ''}`,
      undefined,
      base,
    ),
    // 选择器底栏「新建文件夹」:在 parent 下建一层子目录,成功返回 { path, name }。
    fsMkdir: (parent, name) => request('POST', '/api/fs/mkdir', { parent, name }, base),

    listFiles: (cwd, path, showHidden = false, showNoise = false) => {
      const qs = `?cwd=${encodeURIComponent(cwd)}&path=${encodeURIComponent(path || '')}`
                 + (showHidden ? '&show_hidden=1' : '')
                 + (showNoise ? '&show_noise=1' : '');
      return request('GET', '/api/files' + qs, undefined, base);
    },

    // 走实际查看器的读取路径，尤其是 PPTX 的大小上限与普通 blob 不同。
    checkFilePreview: (cwd, path, kind, signal) => {
      const route = {
        image: 'files/blob', pdf: 'files/blob',
        word: 'documents/document', spreadsheet: 'documents/document',
        presentation: 'slides/document', editable: 'files/editable',
      }[kind] || 'files/content';
      return request('GET', `/api/${route}?${fileQuery(cwd, path)}&check_only=1`, undefined, base, { signal });
    },

    // SidePanel "预览" tab — 读单文件原文。返回 string(text body),不是 JSON,
    // 所以走自己的 fetch + r.text() 而非通用 request()。失败抛 ApiError(同 request 风格)。
    // 415 body 形如 {error:"file too large", size:N},供前端提示用户。
    readFile: async (cwd, path) => {
      const qs = `?cwd=${encodeURIComponent(cwd)}&path=${encodeURIComponent(path)}`;
      const headers = {};
      const token = baseToken(base);
      if (token) headers['X-ACECode-Token'] = token;
      const resp = await fetch(fullUrl('/api/files/content' + qs, base), {
        method: 'GET',
        headers,
      });
      if (!resp.ok) {
        let parsed = null;
        const ctype = resp.headers.get('Content-Type') || '';
        if (ctype.includes('application/json')) {
          parsed = await resp.json().catch(() => null);
        } else {
          parsed = await resp.text().catch(() => '');
        }
        throw new ApiError(resp.status, parsed);
      }
      return resp.text();
    },

    // Desktop-only safe text editing. The GET response includes a revision of
    // the original bytes; PUT must echo it so the daemon can reject stale drafts.
    readEditableFile: (cwd, path) => {
      const qs = `?cwd=${encodeURIComponent(cwd)}&path=${encodeURIComponent(path)}`;
      return request('GET', '/api/files/editable' + qs, undefined, base);
    },
    // HTML 文件预览:登记页面资源站点,返回 {id, prefix, entry, url}。url 是入口文件的完整地址,
    // 隔离框的 <base href> 由它得出(docs/html-preview.md)。
    htmlSite: async (cwd, path) => {
      const result = await request('POST', '/api/files/html-site', { cwd, path }, base);
      const relative = `${result?.prefix || ''}${result?.entry || ''}`;
      const origin = fullUrl('', base) || globalThis.location?.origin || '';
      return { ...result, url: relative ? new URL(relative, origin || undefined).href : '' };
    },
    saveEditableFile: (cwd, path, text, readId) => request(
      'PUT',
      '/api/files/editable',
      { cwd, path, text, read_id: readId },
      base,
    ),

    // 幻灯片编辑器(docs/slides.md)。正文是整份 pptx,版本号和能否编辑放在响应头里。
    readSlides: async (cwd, path) => {
      const resp = await binaryRequest('GET', `/api/slides/document?${fileQuery(cwd, path)}`, undefined, base);
      const font = resp.headers.get('X-Slides-East-Asian-Font') || '';
      return {
        bytes: new Uint8Array(await resp.arrayBuffer()),
        revision: resp.headers.get('X-Slides-Revision') || '',
        editable: resp.headers.get('X-Slides-Editable') === '1',
        eastAsianFont: font ? new TextDecoder().decode(Uint8Array.from(atob(font), (c) => c.charCodeAt(0))) : '',
      };
    },
    slidesRevision: (cwd, path) => request('GET', `/api/slides/revision?${fileQuery(cwd, path)}`, undefined, base),
    saveSlides: async (cwd, path, revision, bytes) => {
      const url = `/api/slides/document?${fileQuery(cwd, path)}&revision=${encodeURIComponent(revision)}`;
      return (await binaryRequest('PUT', url, bytes, base)).json();
    },
    // 在 cwd 里新建一份空白的,返回 { path, revision };重名时后台自己加序号。
    newSlides: (cwd, name, theme) => request('POST', '/api/slides/new', { cwd, name, theme }, base),
    // 引擎做不了的修改交给后台:指令与对话里的 pptx_edit 相同,改完直接存盘,返回 { revision, done }。
    editSlides: (cwd, path, revision, edits) =>
      request('POST', '/api/slides/edit', { cwd, path, revision, edits }, base, { timeoutMs: 60000 }),
    // 页面和别处同时改了文件时合并:before 是分开之前的内容,mine 是页面现在的。合不了抛 409。
    mergeSlides: async (cwd, path, before, mine) => {
      const url = `/api/slides/merge?${fileQuery(cwd, path)}&base=${before.length}`;
      return (await binaryRequest('POST', url, new Blob([before, mine]), base)).json();
    },
    // source 是复制那一刻的整份内容。query 带 shapes 贴对象,带 slides 贴整页。
    pasteSlides: (cwd, path, revision, source, query) =>
      binaryRequest('POST', `/api/slides/paste?${fileQuery(cwd, path)}&${new URLSearchParams({ revision, ...query })}`, source, base).then((r) => r.json()),
    slidesPlayback: (cwd, path) => request('GET', `/api/slides/playback?${fileQuery(cwd, path)}`, undefined, base),
    // 各版式里占位符的位置(EMU),画版式示意图用:{ layouts: [{ part, name, boxes: [{ type, x, y, width, height }] }] }。
    slidesLayouts: (cwd, path) => request('GET', `/api/slides/layouts?${fileQuery(cwd, path)}`, undefined, base),
    slidesChart: (cwd, path, part) =>
      request('GET', `/api/slides/chart?${fileQuery(cwd, path)}&part=${encodeURIComponent(part)}`, undefined, base),
    slidesFonts: (faces) => request('POST', '/api/slides/fonts', { faces }, base, { timeoutMs: 60000 }),
    slidesFontFile: async ({ family, bold, italic }) => {
      const query = `family=${encodeURIComponent(family)}&bold=${bold ? 1 : 0}&italic=${italic ? 1 : 0}`;
      return (await binaryRequest('GET', `/api/slides/font-file?${query}`, undefined, base)).arrayBuffer();
    },

    // Word 和 Excel 预览(docs/documents.md)。Word 给的是每段开头带编号书签的副本,书签名的前缀在 prefix 里。
    readDocument: async (cwd, path) => {
      const resp = await binaryRequest('GET', `/api/documents/document?${fileQuery(cwd, path)}`, undefined, base);
      return {
        blob: await resp.blob(),
        revision: resp.headers.get('X-Document-Revision') || '',
        editable: resp.headers.get('X-Document-Editable') === '1',
        prefix: resp.headers.get('X-Document-Paragraph-Prefix') || '',
      };
    },
    // 表格的值、公式、格式和行列大小(sheet_view.hpp)。
    documentWorkbook: (cwd, path) => request('GET', `/api/documents/workbook?${fileQuery(cwd, path)}`, undefined, base, { timeoutMs: 60000 }),
    documentRevision: (cwd, path) => request('GET', `/api/documents/revision?${fileQuery(cwd, path)}`, undefined, base),
    // Word 每一段的编号、原文和不能改的原因。
    documentOutline: (cwd, path) => request('GET', `/api/documents/outline?${fileQuery(cwd, path)}`, undefined, base),
    // edits 与对话工具 docx_edit / xlsx_edit 的指令相同。
    editDocument: (cwd, path, revision, edits) => request('POST', '/api/documents/edit', { cwd, path, revision, edits }, base, { timeoutMs: 60000 }),
    undoDocument: (cwd, path, redo = false) => request('POST', '/api/documents/undo', { cwd, path, redo }, base, { timeoutMs: 60000 }),

    // SidePanel browser-native previews use an authenticated binary fetch. A
    // plain <img>/<object data="/api/..."> cannot attach the daemon token header.
    exportFile: (cwd, path) => request('POST', '/api/files/export', { cwd, path }, base, { timeoutMs: NO_TIMEOUT }),
    exportMermaid: (filename, blob) => request(
      'POST', `/api/files/export-mermaid?filename=${encodeURIComponent(filename)}`, blob, base,
      { rawBody: true, contentType: 'application/octet-stream', timeoutMs: NO_TIMEOUT }),
    // 右侧文件树「从系统拖进来」:把本机绝对路径 sources 复制进工作区目录 dir(相对 cwd,'' 为根)。
    // conflict:'ask'(默认,有同名项时 409 + conflicts,什么都不写)/ 'replace' / 'keep_both'。
    // 只有桌面版托管的 daemon 开放。复制大文件夹可能很久,不设超时。
    importFiles: (cwd, dir, sources, conflict = 'ask') => request(
      'POST', '/api/files/import', { cwd, dir: dir || '', sources, conflict }, base, { timeoutMs: NO_TIMEOUT },
    ),

    readFileBlob: async (cwd, path, { download = false } = {}) => {
      const qs = `?cwd=${encodeURIComponent(cwd)}&path=${encodeURIComponent(path)}`
        + (download ? '&download=1' : '');
      const headers = {};
      const token = baseToken(base);
      if (token) headers['X-ACECode-Token'] = token;
      const resp = await fetch(fullUrl('/api/files/blob' + qs, base), {
        method: 'GET',
        headers,
      });
      if (!resp.ok) {
        let parsed = null;
        const ctype = resp.headers.get('Content-Type') || '';
        if (ctype.includes('application/json')) {
          parsed = await resp.json().catch(() => null);
        } else {
          parsed = await resp.text().catch(() => '');
        }
        throw new ApiError(resp.status, parsed);
      }
      return resp.blob();
    },
  };
  Object.defineProperty(client, API_CONNECTION_SCOPE, {
    enumerable: false,
    value: () => connectionScopeForBase(base),
  });
  client.snapshotConnection = () => createApi({ origin: baseOrigin(base), token: baseToken(base) });
  return client;
}

export const api = createApi();

// Search/session catalog 与 Desktop 可见 workspace 是两个独立集合。
// 并行读取后保留 catalog 的局部扫描错误;任一端整体失败也不丢掉另一端数据。
export async function mergeGlobalSessionsAndWorkspaces({
  listGlobalSessions,
  listWorkspaces,
}) {
  const [catalogResult, workspacesResult] = await Promise.allSettled([
    Promise.resolve().then(() => listGlobalSessions()),
    Promise.resolve().then(() => listWorkspaces()),
  ]);

  let sessions = [];
  let workspaces = [];
  let progress = null;
  let nextCursor = null;
  const errors = [];

  for (const settled of [catalogResult, workspacesResult]) {
    if (settled.status === 'rejected' && settled.reason?.name === 'AbortError') {
      throw settled.reason;
    }
  }

  if (catalogResult.status === 'fulfilled') {
    const payload = catalogResult.value;
    sessions = Array.isArray(payload)
      ? payload
      : (Array.isArray(payload?.sessions) ? payload.sessions : []);
    progress = payload && !Array.isArray(payload) ? (payload.progress || null) : null;
    nextCursor = payload && !Array.isArray(payload) ? (payload.next_cursor || null) : null;
    const catalogErrors = Array.isArray(payload?.errors) ? payload.errors : [];
    for (const error of catalogErrors) {
      if (error && typeof error === 'object') {
        errors.push({ hash: '', name: '', ...error });
      } else {
        errors.push({ hash: '', name: '', message: String(error || '') });
      }
    }
  } else {
    errors.push({
      hash: '',
      name: '',
      message: (catalogResult.reason && catalogResult.reason.message)
        || String(catalogResult.reason || ''),
    });
  }

  if (workspacesResult.status === 'fulfilled') {
    workspaces = Array.isArray(workspacesResult.value) ? workspacesResult.value : [];
  } else {
    errors.push({
      hash: '',
      name: 'workspace list',
      message: (workspacesResult.reason && workspacesResult.reason.message)
        || String(workspacesResult.reason || ''),
    });
  }

  return { sessions, workspaces, errors, progress, next_cursor: nextCursor };
}

// 抽出便于单测:对每个 workspace 并行 listSessions,同时从兼容 /api/sessions
// 数据源筛出 no_workspace 会话。失败收集到 errors[],成功扁平化到 sessions[],
// 并把原始 workspace 列表一并返回给 SearchPalette 的「项目」分栏。
export async function mergeAllWorkspaceSessions({
  listWorkspaces,
  listSessions,
  listNoWorkspaceSessions,
}) {
  let workspaces = [];
  try {
    const list = await listWorkspaces();
    workspaces = Array.isArray(list) ? list : [];
  } catch (e) {
    return {
      sessions: [],
      workspaces: [],
      errors: [{ hash: '', name: '', message: (e && e.message) || String(e) }],
    };
  }
  const loaders = workspaces.map(async (w) => {
    const list = await listSessions(w.hash);
    return { kind: 'workspace', ws: w, list: Array.isArray(list) ? list : [] };
  });
  if (typeof listNoWorkspaceSessions === 'function') {
    loaders.push((async () => {
      const list = await listNoWorkspaceSessions();
      return {
        kind: 'no-workspace',
        ws: null,
        list: Array.isArray(list)
          ? list.filter((session) => !!(session?.no_workspace || session?.noWorkspace))
          : [],
      };
    })());
  }
  const settled = await Promise.allSettled(loaders);
  const sessions = [];
  const errors = [];
  const seen = new Set();
  for (let i = 0; i < settled.length; ++i) {
    const r = settled[i];
    const w = workspaces[i] || null;
    if (r.status === 'fulfilled') {
      if (r.value.kind === 'no-workspace') {
        for (const s of r.value.list) {
          const id = s?.id || s?.session_id || s?.sessionId || '';
          const key = `no-workspace::${id}`;
          if (id && seen.has(key)) continue;
          if (id) seen.add(key);
          sessions.push({
            ...s,
            no_workspace: true,
            workspace_hash: '',
            workspaceName: '无工作区',
            cwd: '',
          });
        }
        continue;
      }
      for (const s of r.value.list) {
        const workspaceHash = s.workspace_hash || r.value.ws.hash;
        const id = s?.id || s?.session_id || s?.sessionId || '';
        const key = `${workspaceHash}::${id}`;
        if (id && seen.has(key)) continue;
        if (id) seen.add(key);
        sessions.push({
          ...s,
          workspace_hash: workspaceHash,
          workspaceName: r.value.ws.name || r.value.ws.cwd || r.value.ws.hash,
          cwd: s.cwd || r.value.ws.cwd,
        });
      }
    } else {
      const noWorkspaceFailure = i >= workspaces.length;
      errors.push({
        hash: noWorkspaceFailure ? '' : w.hash,
        name: noWorkspaceFailure ? '无工作区' : (w.name || w.cwd || w.hash),
        message: (r.reason && r.reason.message) || String(r.reason || ''),
      });
    }
  }
  return { sessions, workspaces, errors };
}
