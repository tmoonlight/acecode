// 插件网页配置页(settingsActions 的 page 动作,openspec add-plugin-settings-actions D10)。
//
// 页面以纯文本从 daemon 取回,放进只有 allow-scripts(加表单与弹框)的 srcdoc 隔离框:源是不透明的,
// 拿不到页面的 cookie / 存储,CSP 作为文档第一个元素禁止一切网络请求(daemon 本来也拒绝来源不是本机的
// 写请求)。页面能做的事全部经 window.acecode.plugin 交给宿主:
//   getOptions / setOptions / onOptionsChanged / notify / openExternal / close / invoke
// 宿主按 iframe 实例绑定插件名并核对 event.source,消息里带的插件名一概不认。
// 注入脚本会被序列化进隔离框,不能写中文字面量。

export const PLUGIN_PAGE_CSP =
  "default-src 'none'; script-src 'unsafe-inline'; style-src 'unsafe-inline'; img-src data: blob:; " +
  "font-src data:; media-src data: blob:; form-action 'none'";

export const PLUGIN_PAGE_METHODS = ['getOptions', 'setOptions', 'notify', 'openExternal', 'close', 'invoke'];

const MAX_NOTIFY_LENGTH = 500;

export function newPluginPageChannel(random = Math.random) {
  return `page-${Date.now().toString(36)}-${random().toString(36).slice(2, 12)}`;
}

// 页面里的 window.acecode.plugin。每次调用一个编号,宿主按编号回结果;宿主推来的选项变化
// 交给 onOptionsChanged 的回调;页面里按 Esc(页面自己没拦下时)请宿主关掉对话框。
export function pluginPageBridgeScript(channel) {
  const id = JSON.stringify(String(channel));
  return `<script>(function(){
var channel=${id};var seq=0;var pending={};var listeners=[];
function call(method,params){return new Promise(function(resolve,reject){var n=++seq;pending[n]={resolve:resolve,reject:reject};
parent.postMessage({acecodePluginPage:channel,id:n,method:method,params:params===undefined?null:params},'*');});}
window.addEventListener('message',function(event){if(event.source!==parent)return;var m=event.data;
if(!m||m.acecodePluginPage!==channel)return;
if(m.event==='options'){listeners.slice().forEach(function(cb){try{cb(m.payload);}catch(e){}});return;}
var p=pending[m.id];if(!p)return;delete pending[m.id];if(m.ok)p.resolve(m.result);else p.reject(new Error(m.error||'failed'));});
window.addEventListener('keydown',function(event){if(event.key==='Escape'&&!event.defaultPrevented)call('close',null);});
var api={
getOptions:function(){return call('getOptions');},
setOptions:function(patch){return call('setOptions',patch);},
onOptionsChanged:function(cb){if(typeof cb!=='function')return function(){};listeners.push(cb);
return function(){listeners=listeners.filter(function(x){return x!==cb;});};},
notify:function(text,level){return call('notify',{text:String(text),level:level||'info'});},
openExternal:function(url){return call('openExternal',{url:String(url)});},
close:function(result){return call('close',result===undefined?null:result);},
invoke:function(action,args){return call('invoke',{action:String(action),args:args||{}});}};
try{Object.defineProperty(window,'acecode',{value:Object.freeze({plugin:Object.freeze(api)})});}catch(e){window.acecode={plugin:api};}
})();</script>`;
}

// CSP 必须是文档第一个元素:插件页面里任何位置的脚本都在它之后解析;桥接脚本紧跟其后,
// 插件自己的脚本运行时 window.acecode 已经在了。
export function buildPluginPageSrcdoc(html, channel) {
  const meta = `<meta http-equiv="Content-Security-Policy" content="${PLUGIN_PAGE_CSP}">`;
  const body = String(html || '').replace(/^\s*<!doctype[^>]*>/i, '');
  return '<!doctype html>' + meta + pluginPageBridgeScript(channel) + body;
}

// 隔离框发来的一条调用。不是这个通道的返回 null;方法不认识的带 invalid,宿主照样回一个失败。
export function parsePluginPageMessage(data, channel) {
  if (!data || typeof data !== 'object' || data.acecodePluginPage !== channel) return null;
  if (data.event !== undefined) return null;
  const id = Number(data.id);
  if (!Number.isInteger(id) || id <= 0) return null;
  const method = String(data.method || '');
  if (!PLUGIN_PAGE_METHODS.includes(method)) return { id, method, invalid: true };
  return { id, method, params: data.params ?? null };
}

// getOptions / onOptionsChanged 交给页面的选项:普通选项给值,敏感选项只说填没填。
export function pluginPageOptionsSnapshot(plugin, changed = []) {
  const values = {};
  const hasValue = {};
  for (const option of plugin?.options || []) {
    if (option.sensitive) hasValue[option.key] = option.hasValue === true;
    else values[option.key] = option.value;
  }
  return { values, hasValue, changed: Array.isArray(changed) ? changed.map(String) : [], revision: plugin?.optionsRevision || 0 };
}

// openExternal:只收 http(s);在清单 externalOrigins 里的来源直接打开,其它先问用户。
export function pluginPageUrlDecision(url, externalOrigins = []) {
  let parsed;
  try {
    parsed = new URL(String(url || ''));
  } catch {
    return 'reject';
  }
  if (parsed.protocol !== 'https:' && parsed.protocol !== 'http:') return 'reject';
  const origins = (externalOrigins || []).map((origin) => {
    try { return new URL(origin).origin; } catch { return ''; }
  });
  return origins.includes(parsed.origin) ? 'open' : 'confirm';
}

export function pluginPageNotice(params) {
  const text = String(params?.text || '').slice(0, MAX_NOTIFY_LENGTH);
  const level = String(params?.level || 'info');
  return { kind: level === 'ok' ? 'ok' : level === 'error' ? 'err' : 'info', text };
}

// invoke 只收本插件声明过的 command / connector 动作(包括 hidden 的)。
export function pluginPageInvokableAction(plugin, actionId) {
  const id = String(actionId || '');
  return (plugin?.actions || []).find((action) => action.id === id && ['command', 'connector'].includes(action.kind)) || null;
}
