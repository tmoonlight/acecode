// 网页内批注界面(工具条 / 卡片)的主界面这一侧。
//
// 界面本身画在被批注的网页里(src/apps/desktop/page_annotation_chrome_runtime.hpp),
// 主界面只做两件事:把文案、颜色、图标、计数算好传过去;把页内提出的保存 / 发送 / 丢弃办掉。
// 页内动作以 snapshot.intent 的形式随轮询回来,办完用 result 回执。

import { localizedAnnotationSendError } from './annotationSubmission.js';
import { interfaceIconData } from './interfaceIcons.js';
import { pageAnnotationPendingCount } from './pageAnnotationCount.js';
import { primaryKeyLabel } from './shortcutBindings.js';

const THEME_TOKENS = [
  '--ace-surface', '--ace-surface-hi', '--ace-surface-alt',
  '--ace-fg', '--ace-fg-2', '--ace-fg-mute', '--ace-accent', '--ace-accent-rgb', '--ace-accent-bg',
  '--ace-border', '--ace-border-soft', '--ace-danger', '--ace-shadow-lg',
  '--ace-font-size-13', '--ace-scrollbar-thumb-color', '--ace-scrollbar-thumb-hover-color',
];

// 页内按钮用的图标,与主界面是同一套(interfaceIcons.js)。
const ICONS = {
  grip: ['GripVertical'], hide: ['EyeOff'], original: ['Compare'], discard: ['Delete'], exit: ['Close'],
  adjust: ['Sliders', 14], reset: ['Undo', 12], open: ['ExpandDown', 12], expand: ['ExpandRight', 12], check: ['Check', 14],
  link: ['Link', 12],
};
export const pageAnnotationChromeIcons = () => Object.fromEntries(
  Object.entries(ICONS).map(([key, [name, size]]) => [key, interfaceIconData(name, size)]),
);

// 字段名的文案:name 是控件的无障碍名称,side 是展开内外边距时行首的短标签。
function fieldLabels() {
  const names = {
    color: '文字颜色',
    'background-color': '背景颜色',
    'font-family': '字体',
    'font-size': '字号',
    'font-weight': '字重',
    'border-radius': '圆角',
    'border-color': '边框颜色',
    'border-width': '边框宽度',
    opacity: '不透明度',
    'letter-spacing': '字间距',
    'word-spacing': '词间距',
    width: '宽度',
    height: '高度',
    'row-gap': '行间距',
    'column-gap': '列间距',
    'padding-top': '上内边距',
    'padding-right': '右内边距',
    'padding-bottom': '下内边距',
    'padding-left': '左内边距',
    'margin-top': '上外边距',
    'margin-right': '右外边距',
    'margin-bottom': '下外边距',
    'margin-left': '左外边距',
  };
  const sides = { top: '上', right: '右', bottom: '底部', left: '左' };
  const fields = {};
  for (const [field, name] of Object.entries(names)) {
    const side = /^(?:padding|margin)-(\w+)$/.exec(field)?.[1];
    fields[field] = {
      name,
      reset: `恢复${name}`,
      ...(field === 'font-family' || field === 'font-weight' ? { options: `${name}选项` } : {}),
      ...(field.endsWith('color') ? { swatch: `${name}色板` } : {}),
      ...(side ? { side: sides[side] } : {}),
    };
  }
  return fields;
}

function spacingLabels(name) {
  const vertical = '垂直值';
  const horizontal = '水平值';
  return {
    name,
    expand: `展开${name}`,
    collapse: `收起${name}`,
    vertical: [`锁定${name}${vertical}`, `解锁${name}${vertical}`],
    horizontal: [`锁定${name}${horizontal}`, `解锁${name}${horizontal}`],
  };
}

export function pageAnnotationChromeLabels() {
  return {
    toolbar: '正在批注',
    move: '移动工具栏',
    hide: '隐藏标记',
    original: '按住查看原始页面',
    exit: '退出批注模式',
    note: '请先选择对话',
    sending: '发送中',
    failed: '网页批注操作失败',
    discard: {
      action: '丢弃批注',
      title: '丢弃当前页面的批注?',
      lines: ['这一页的所有编辑都将被移除', '其他页签的待发批注不受影响'],
      cancel: '取消',
      confirm: '放弃',
    },
    card: {
      title: '网页批注',
      adjust: '调整',
      description: '批注描述',
      placeholder: '添加评论...',
      placeholder_adjust: '描述这些更改...',
      tag: '目标标签',
      region: '区域',
      drag: '拖动批注框',
      cancel: '取消',
      save: '保存批注',
      add: '添加',
      update: '保存',
      keys: `Enter 添加 · ${primaryKeyLabel()}+Enter 发送`,
      ratio: ['锁定宽高比例', '解锁宽高比例'],
      gap: '间隙',
      text: '可见文本',
      spacing: { padding: spacingLabels('内边距'), margin: spacingLabels('外边距') },
    },
    fields: fieldLabels(),
    // 键是页内运行时给出的机器码 / 英文原因,值是给用户看的话。
    errors: {
      invalid_style_value: '样式值无效',
      invalid_current_ratio: '宽或高为 0，无法锁定比例',
      original_view_active: '正在查看原始页面，暂时不能编辑',
      invalid_text: '文本超出可编辑上限，或该内容不可见',
      stale_text_nodes: '文本节点已变化，请取消后重新选择元素',
      'Text exceeds the editable limit or is not visible content': '文本超出可编辑上限，或该内容不可见',
      'Text nodes changed; cancel and select the element again': '文本节点已变化，请取消后重新选择元素',
    },
  };
}

// 原生侧的英文原因换成产品文案;认不出的给一句通用的话,不把英文码露给用户。
export function pageAnnotationSaveError(error) {
  if (error === 'Annotation was removed while editing') return '这条批注已被删除';
  if (error === 'Invalid or stale annotation result' || error === 'Invalid annotation draft') return '批注目标已失效';
  return '网页批注操作失败';
}

// 桌面壳比网页旧时(刚升级、还没重启)不认识这些字段,用已有的「不支持」提示代替英文原因。
export function pageAnnotationCommandError(error) {
  if (error === 'Unsupported annotation field' || error === 'Unsupported annotation action') {
    return '当前桌面版本不支持网页批注';
  }
  return error || '网页批注操作失败';
}

export function readPageAnnotationTheme(win = globalThis.window) {
  const root = win?.document?.documentElement;
  const styles = root && win.getComputedStyle?.(root);
  if (!styles) return {};
  const body = win.getComputedStyle(win.document.body);
  const theme = {};
  for (const token of THEME_TOKENS) {
    const value = styles.getPropertyValue(token).trim();
    if (value) theme[token] = value;
  }
  return {
    theme,
    font: body.fontFamily,
    font_size: body.fontSize,
    lang: root.lang || '',
    color_scheme: styles.colorScheme === 'dark' || root.dataset?.theme === 'dark' ? 'dark' : 'light',
    pixel_ratio: win.devicePixelRatio || 1,
  };
}

export function pageAnnotationChromeConfig({
  snapshot, sessionId, sending = false, sendError = '', labels = pageAnnotationChromeLabels(), theme = {},
}) {
  const count = pageAnnotationPendingCount(snapshot);
  const notes = (Array.isArray(snapshot?.records) ? snapshot.records : [])
    .filter((record) => record.description).map((record) => [record.number, record.description]);
  return {
    labels,
    icons: pageAnnotationChromeIcons(),
    ...theme,
    notes: Object.fromEntries(notes),
    count_label: `正在批注 · ${count}`,
    send_label: count ? `发送 ${count}` : '发送',
    send_tip: count ? `发送 ${count} 条批注` : '发送',
    has_session: !!sessionId,
    can_send: !!sessionId && count > 0,
    can_discard: count > 0,
    sending,
    send_error: sendError,
  };
}

export function createPageAnnotationChrome({
  controller, client, readConfig, submit, onSaved = () => {},
}) {
  let disposed = false;
  let sending = false;
  let sendError = '';
  let documentId = '';
  let sent = {};
  const handled = new Set();
  const config = () => ({ client, ...readConfig(controller.getSnapshot(), { sending, sendError }) });
  const remember = (id, values) => {
    documentId = id;
    for (const [key, value] of Object.entries(values)) sent[key] = JSON.stringify(value);
  };
  // 只传变了的那几项;换了文档(页内界面是新的)就整份重传。
  const push = async (extra = {}) => {
    const snapshot = controller.getSnapshot();
    if (disposed || !snapshot.active || !snapshot.document_id) return { ok: true };
    if (documentId !== snapshot.document_id) sent = {};
    const patch = Object.fromEntries(Object.entries(config())
      .filter(([key, value]) => sent[key] !== JSON.stringify(value)));
    if (!Object.keys(patch).length && !Object.keys(extra).length) return { ok: true };
    remember(snapshot.document_id, patch);
    const result = await controller.command('set_chrome', { chrome: { ...patch, ...extra } });
    if (result?.ok !== true) documentId = '';
    return result;
  };
  const send = async () => {
    if (sending) return;
    sending = true;
    sendError = '';
    void push();
    let result;
    try { result = await submit(); }
    catch (error) { result = { ok: false, error: String(error?.message || error) }; }
    sending = false;
    sendError = result?.ok === false ? localizedAnnotationSendError(result.error) : '';
    await push();
  };
  const handle = async (intent) => {
    if (intent.type === 'send') {
      const flight = send();
      await push({ result: { seq: intent.seq, ok: true } });
      await flight;
      return;
    }
    const result = intent.type === 'save'
      ? await controller.command('save', { description: intent.description })
      : await controller.command('discard');
    if (result?.ok !== true) {
      await push({ result: { seq: intent.seq, ok: false, error: pageAnnotationSaveError(result?.error) } });
      return;
    }
    if (intent.type === 'save') {
      onSaved(result.annotations);
      if (intent.send) { await send(); return; }
    }
    await push();
  };
  return {
    startFields() {
      sent = {};
      return { chrome: config() };
    },
    started(result) {
      if (result?.ok === true) remember(controller.getSnapshot().document_id, config());
    },
    // 每次读到新状态后调用:先办页内提出的事,再把变了的文案 / 计数送过去。
    tick() {
      const { intent, document_id: id } = controller.getSnapshot();
      const key = intent ? `${id}:${intent.seq}` : '';
      if (intent && intent.client === client && !handled.has(key)) {
        handled.add(key);
        return handle(intent);
      }
      return push();
    },
    captured: () => push({ captured: true }),
    dispose() { disposed = true; },
  };
}
