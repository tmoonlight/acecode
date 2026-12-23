// 插件设置页的数据整形。服务端 /api/plugins 返回 build_plugin_report 的 JSON。

export const PLUGIN_SCOPES = ['user', 'project', 'local'];

function optionalBool(value) {
  return typeof value === 'boolean' ? value : null;
}

// 设置页按钮(说明文件 settingsActions)。kind:url / connector / command / page。
export function normalizePluginAction(raw) {
  const a = raw && typeof raw === 'object' ? raw : {};
  return {
    id: String(a.id || ''),
    title: String(a.title || a.id || ''),
    kind: String(a.kind || ''),
    hidden: a.hidden === true,
    url: String(a.url || ''),
    action: String(a.action || ''),
    command: String(a.command || ''),
    resident: a.resident === true,
    timeoutMs: Number.isFinite(Number(a.timeoutMs)) && Number(a.timeoutMs) > 0 ? Number(a.timeoutMs) : 60000,
    trusted: a.trusted === true,
    page: String(a.page || ''),
    externalOrigins: Array.isArray(a.externalOrigins) ? a.externalOrigins.map(String) : [],
  };
}

function normalizePluginOption(o) {
  return {
    key: String(o?.key || ''),
    type: String(o?.type || 'string'),
    title: String(o?.title || o?.key || ''),
    description: String(o?.description || ''),
    sensitive: o?.sensitive === true,
    // 敏感选项只写不读:服务端只说填没填。
    hasValue: o?.hasValue === true,
    value: o?.sensitive === true || o?.value === undefined ? null : o.value,
    min: typeof o?.min === 'number' ? o.min : undefined,
    max: typeof o?.max === 'number' ? o.max : undefined,
  };
}

export function normalizePlugin(raw) {
  const p = raw && typeof raw === 'object' ? raw : {};
  const list = (value) => (Array.isArray(value) ? value : []);
  const hooks = p.hooks && typeof p.hooks === 'object' ? p.hooks : {};
  const compat = p.compat && typeof p.compat === 'object' ? p.compat : {};
  return {
    name: String(p.name || ''),
    displayName: String(p.displayName || p.name || ''),
    version: String(p.version || ''),
    description: String(p.description || ''),
    author: String(p.author || ''),
    // 自带图标的版本,没有图标时是空串(旧版 daemon 没有这个字段)。
    icon: String(p.icon || ''),
    enabled: p.enabled !== false,
    // 分层启用:全局(安装记录)< 项目 .acecode/settings.json < 本机 .acecode/settings.local.json。
    // 只有带工作区读取时服务端才给后两层,没写的层是 null。
    userEnabled: typeof p.userEnabled === 'boolean' ? p.userEnabled : p.enabled !== false,
    projectEnabled: optionalBool(p.projectEnabled),
    localEnabled: optionalBool(p.localEnabled),
    enabledSource: PLUGIN_SCOPES.includes(p.enabledSource) ? p.enabledSource : 'user',
    broken: p.broken === true,
    format: String(p.format || ''),
    source: {
      type: String(p.source?.type || ''),
      ref: String(p.source?.ref || ''),
    },
    skills: list(p.skills).map((s) => String(s?.name || '')).filter(Boolean),
    commands: list(p.commands).map((c) => String(c?.name || '')).filter(Boolean),
    agents: list(p.agents).map((a) => String(a?.name || '')).filter(Boolean),
    hookEvents: list(hooks.events).map(String),
    hookCommands: list(hooks.commands).map(String),
    // 还没被信任的钩子命令条数:大于 0 时页面请用户看过命令再信任,信任之前这些钩子不运行。
    hooksPending: Number(hooks.pending) > 0 ? Math.floor(Number(hooks.pending)) : 0,
    // 插件自带的消息通道:装好并启用后出现在 设置 > 消息通道,用户点「连接」才会运行 command。
    channels: list(p.channels).map((c) => ({
      name: String(c?.name || ''),
      label: String(c?.label || c?.name || ''),
      command: String(c?.command || ''),
    })).filter((c) => c.name),
    mcp: list(p.mcp).map((m) => ({
      id: String(m?.id || ''),
      command: String(m?.command || ''),
      url: String(m?.url || ''),
    })).filter((m) => m.id),
    effects: list(p.effects).map((e) => String(e?.name || '')).filter(Boolean),
    options: list(p.options).map(normalizePluginOption).filter((o) => o.key),
    optionsRevision: Number.isFinite(Number(p.optionsRevision)) ? Number(p.optionsRevision) : 0,
    // 最近一次 plugin_options_changed 里变了的键(插件网页配置页的 onOptionsChanged 用)。
    optionsChanged: [],
    actions: list(p.actions).map(normalizePluginAction).filter((a) => a.id && a.kind),
    // 还在运行的 command 动作(常驻的按钮旁边有「停止」)。
    runningActions: list(p.runningActions).map(String).filter(Boolean),
    compat: {
      converted: list(compat.converted),
      ignored: list(compat.ignored),
      needsFix: list(compat.needs_fix),
    },
  };
}

// GET /api/plugins?workspace= 的 workspace 段:工作区设置文件的位置与缺失的插件;没选工作区时为 null。
export function normalizeWorkspacePluginSettings(data) {
  const w = data?.workspace;
  if (!w || typeof w !== 'object') return null;
  return {
    projectRoot: String(w.projectRoot || ''),
    projectSettings: String(w.projectSettings || ''),
    localSettings: String(w.localSettings || ''),
    missing: Array.isArray(w.missing) ? w.missing.map(String).filter(Boolean) : [],
  };
}

// 选了工作区时卡片开关写本机层(只影响自己)。新值与上一级(项目层,没有则全局)一致时
// 删掉本机覆盖而不是重复写一遍,设置文件保持干净。
export function workspaceTogglePatch(plugin, enabled) {
  const inherited = plugin.projectEnabled ?? plugin.userEnabled;
  return { scope: 'local', enabled: enabled === inherited ? null : enabled };
}

export function normalizePluginList(data) {
  const raw = Array.isArray(data?.plugins) ? data.plugins : [];
  return raw.map(normalizePlugin).filter((p) => p.name)
    .sort((a, b) => a.displayName.localeCompare(b.displayName));
}

export function replacePlugin(list, plugin) {
  const next = normalizePlugin(plugin);
  if (!next.name) return list;
  const found = list.some((p) => p.name === next.name);
  const out = found ? list.map((p) => (p.name === next.name ? next : p)) : [...list, next];
  return out.sort((a, b) => a.displayName.localeCompare(b.displayName));
}

// 会运行的程序与会访问的地址:安装确认与详情里都要让用户看到。
export function pluginRunsAndUrls(plugin) {
  const runs = [...plugin.hookCommands];
  const urls = [];
  for (const channel of plugin.channels) {
    if (channel.command) runs.push(channel.command);
  }
  for (const server of plugin.mcp) {
    if (server.command) runs.push(server.command);
    if (server.url) urls.push(server.url);
  }
  for (const action of plugin.actions || []) {
    if (action.kind === 'command' && action.command) runs.push(action.command);
    if (action.kind === 'url' && action.url) urls.push(action.url);
  }
  return { runs, urls };
}

export function compatItemText(item) {
  const code = String(item?.code || '');
  const detail = String(item?.detail || '');
  switch (code) {
    case 'manifest_format': return `插件说明文件来自 ${detail}`;
    case 'plugin_root_variable': return '插件目录变量已自动替换';
    case 'agents': return `${detail} 个子代理定义暂不加载`;
    case 'manifest_field': return `不支持的字段：${detail}`;
    case 'hook_event': return `ACECode 不会触发的钩子事件：${detail}`;
    case 'hook_handler_type': return `只运行命令型钩子，已跳过：${detail}`;
    case 'hook_async': return `异步钩子已跳过：${detail}`;
    case 'settings_action': return `设置页按钮写法有误：${detail}`;
    case 'mcp_server': return detail;
    case 'channel_manifest': return `消息通道清单有问题：${detail}`;
    case 'posix_hook': return `${detail} 钩子需要 POSIX shell，在 Windows 上会失败`;
    case 'hook_tool_input_env': return `${detail} 钩子读取 $TOOL_INPUT，应改为读取标准输入的 JSON`;
    default: return detail ? `${code}: ${detail}` : code;
  }
}

// 安装 / 导入接口返回的插件里,哪些还有钩子命令等用户信任(安装后逐个弹确认)。
export function pluginsAwaitingHookTrust(rawPlugins) {
  return (Array.isArray(rawPlugins) ? rawPlugins : [])
    .map(normalizePlugin)
    .filter((plugin) => plugin.name && plugin.enabled && plugin.hooksPending > 0 && plugin.hookCommands.length > 0);
}

export function pluginOptionPatch(option, rawValue) {
  // 敏感选项:字符串存进系统凭据库,null 清除。
  if (option.sensitive) return { [option.key]: rawValue == null || rawValue === '' ? null : String(rawValue) };
  if (option.type === 'boolean') return { [option.key]: rawValue === true };
  if (option.type === 'number') {
    const value = Number(rawValue);
    return Number.isFinite(value) ? { [option.key]: value } : null;
  }
  return { [option.key]: String(rawValue ?? '') };
}

export function importableClaudePlugins(data) {
  const raw = Array.isArray(data?.plugins) ? data.plugins : [];
  return raw.map((p) => ({
    id: String(p?.id || ''),
    name: String(p?.name || ''),
    version: String(p?.version || ''),
    exists: p?.exists === true,
    imported: p?.imported === true,
  })).filter((p) => p.id);
}

// 设置页上要画成按钮的动作:不画 hidden 的,也不画这个版本还不支持的 kind。
export const RENDERED_ACTION_KINDS = ['url', 'connector', 'command', 'page'];
export function visiblePluginActions(plugin, kinds = RENDERED_ACTION_KINDS) {
  return (plugin?.actions || []).filter((action) => !action.hidden && kinds.includes(action.kind));
}

// WebSocket plugin_options_changed:就地换掉这个插件的选项。比手上的 revision 旧的事件丢掉
// (先到的接口返回可能已经比广播新)。
export function applyPluginOptionsEvent(list, payload) {
  const name = String(payload?.plugin || '');
  const revision = Number(payload?.revision);
  if (!name || !Array.isArray(payload?.options)) return list;
  let touched = false;
  const next = list.map((plugin) => {
    if (plugin.name !== name) return plugin;
    if (Number.isFinite(revision) && revision < plugin.optionsRevision) return plugin;
    touched = true;
    return {
      ...plugin,
      options: payload.options.map(normalizePluginOption).filter((o) => o.key),
      optionsRevision: Number.isFinite(revision) ? revision : plugin.optionsRevision,
      optionsChanged: Array.isArray(payload.changed) ? payload.changed.map(String) : [],
    };
  });
  return touched ? next : list;
}

// WebSocket plugin_action 的 started / exit:更新「还在运行」的动作。
export function applyPluginActionEvent(list, payload) {
  const name = String(payload?.plugin || '');
  const action = String(payload?.action || '');
  const type = String(payload?.type || '');
  if (!name || !action || (type !== 'started' && type !== 'exit')) return list;
  let touched = false;
  const next = list.map((plugin) => {
    if (plugin.name !== name) return plugin;
    const running = plugin.runningActions.filter((id) => id !== action);
    if (type === 'started') running.push(action);
    if (running.length === plugin.runningActions.length && running.every((id, i) => id === plugin.runningActions[i])) {
      return plugin;
    }
    touched = true;
    return { ...plugin, runningActions: running };
  });
  return touched ? next : list;
}
