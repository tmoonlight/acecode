'use strict';
// 演示 IM 页面:经 Server-Sent Events 接收消息、草稿、卡片与命令表。
// 消息文字一律经 textContent / 文本节点放进页面,从不使用 innerHTML。

// 按钮的几处细节集中在这里(README「按钮细节」,与 docs/channel-platform-plugin.md 一致):
// index 从 1 开始;判断按钮是否过期只看 card_id,action_id 不参与判断。
const GUESS = {
  questionIndexBase: 1,           // question 卡片的 index 当作从 1 开始(「第 n 个,共 m 个」)
  multiSelectActionId: 'submit',  // 多选提交时 card_action.action_id
  customAnswerActionId: 'custom', // 自己填写答案时 card_action.action_id
};
// menu 的条目、choice 的选项没有 id:按下时用 id、name、value 之一,都没有就用序号。
function itemActionId(item, index) {
  for (const key of ['id', 'name', 'value']) {
    if (typeof item[key] === 'string' && item[key]) return item[key];
    if (typeof item[key] === 'number') return String(item[key]);
  }
  return String(index);
}

const $ = (id) => document.getElementById(id);
const el = {
  title: $('title'), dot: $('dot'), presence: $('presence'), mode: $('mode'), scroller: $('scroller'),
  older: $('older'), list: $('list'), drafts: $('drafts'), empty: $('empty'), jump: $('jump'),
  error: $('error'), palette: $('palette'), form: $('form'), input: $('input'), send: $('send'),
};

const state = {
  serviceUp: false,
  connector: { online: false, name: '', plain: false },
  typing: false,
  commands: [],
  messages: new Map(),   // id -> 消息
  nodes: new Map(),      // id -> 元素
  order: [],             // 升序的消息 id
  drafts: new Map(),     // stream_id -> 草稿
  finished: new Set(),   // 已有最终文本或已丢弃的 stream_id:迟到的片段不再画
  hasMore: false,
  palette: { items: [], active: 0, suppressed: false },
};

// ---------- 小工具 ----------

function h(tag, className, text) {
  const node = document.createElement(tag);
  if (className) node.className = className;
  if (text !== undefined && text !== null) node.textContent = String(text);
  return node;
}

function str(value) {
  return typeof value === 'string' ? value : (typeof value === 'number' ? String(value) : '');
}

function arr(value) {
  return Array.isArray(value) ? value : [];
}

function codePoints(text) {
  let count = 0;
  for (const _ of text) count += 1;
  return count;
}

function formatSize(bytes) {
  if (!(bytes >= 0)) return '';
  if (bytes < 1024) return `${bytes} B`;
  if (bytes < 1024 * 1024) return `${(bytes / 1024).toFixed(1)} KB`;
  return `${(bytes / 1024 / 1024).toFixed(1)} MB`;
}

function clientId() {
  if (window.crypto && typeof crypto.randomUUID === 'function') return crypto.randomUUID();
  const bytes = new Uint8Array(16);
  crypto.getRandomValues(bytes);
  return Array.from(bytes, (b) => b.toString(16).padStart(2, '0')).join('');
}

function nearBottom() {
  const s = el.scroller;
  return s.scrollHeight - s.scrollTop - s.clientHeight < 80;
}

function scrollToBottom() {
  el.scroller.scrollTop = el.scroller.scrollHeight;
  el.jump.hidden = true;
}

function afterChange(follow) {
  if (follow) scrollToBottom();
  else el.jump.hidden = false;
  renderEmpty();
}

function showError(text) {
  el.error.textContent = text || '';
  el.error.hidden = !text;
}

// ---------- Markdown(只做几样,全部用 DOM 节点拼) ----------

const FENCE = /^\s*(`{3,}|~{3,})(.*)$/;
const LIST_ITEM = /^\s*([-*+]|\d{1,9}[.)])\s+/;
const HEADING = /^(#{1,6})\s+(.*)$/;
const QUOTE = /^\s*>\s?/;
const RULE = /^\s*([-*_])(\s*\1){2,}\s*$/;
const INLINE = /`([^`\n]+)`|\*\*([^*\n]+?)\*\*|\[([^\]\n]+)\]\((https?:\/\/[^\s)]+)\)|(https?:\/\/[^\s<>"'`,。;:!?、)」』]+)/g;

function isBlockStart(line) {
  return FENCE.test(line) || LIST_ITEM.test(line) || HEADING.test(line) || QUOTE.test(line) || RULE.test(line);
}

function link(text, url) {
  const a = h('a', 'md-link', text);
  a.href = url;
  a.target = '_blank';
  a.rel = 'noopener noreferrer';
  return a;
}

function appendInline(parent, text) {
  const re = new RegExp(INLINE.source, 'g');
  let last = 0;
  let m;
  while ((m = re.exec(text))) {
    if (m.index > last) parent.append(text.slice(last, m.index));
    if (m[1] !== undefined) parent.append(h('code', 'md-code-inline', m[1]));
    else if (m[2] !== undefined) parent.append(h('strong', '', m[2]));
    else if (m[3] !== undefined) parent.append(link(m[3], m[4]));
    else {
      let url = m[5];
      const trail = url.match(/[.,;:!?)]+$/);
      if (trail) url = url.slice(0, -trail[0].length);
      parent.append(link(url, url));
      if (trail) parent.append(trail[0]);
    }
    last = re.lastIndex;
  }
  if (last < text.length) parent.append(text.slice(last));
}

function renderMarkdown(text, target) {
  const lines = str(text).replace(/\r\n?/g, '\n').split('\n');
  let i = 0;
  while (i < lines.length) {
    const line = lines[i];
    const fence = line.match(FENCE);
    if (fence) {
      const marker = fence[1];
      const code = [];
      i += 1;
      while (i < lines.length && !(lines[i].trim().startsWith(marker) && lines[i].trim().replace(/[`~]/g, '') === '')) {
        code.push(lines[i]);
        i += 1;
      }
      i += 1; // 跳过收尾的围栏;草稿里还没写完的代码块一直到末尾
      const pre = h('pre', 'md-pre');
      pre.append(h('code', '', code.join('\n')));
      target.append(pre);
      continue;
    }
    if (!line.trim()) { i += 1; continue; }
    if (RULE.test(line)) { target.append(h('hr', 'md-rule')); i += 1; continue; }
    const heading = line.match(HEADING);
    if (heading) {
      const p = h('p', 'md-heading');
      appendInline(p, heading[2]);
      target.append(p);
      i += 1;
      continue;
    }
    if (QUOTE.test(line)) {
      const quote = h('blockquote', 'md-quote');
      const inner = [];
      while (i < lines.length && QUOTE.test(lines[i])) { inner.push(lines[i].replace(QUOTE, '')); i += 1; }
      renderMarkdown(inner.join('\n'), quote);
      target.append(quote);
      continue;
    }
    if (LIST_ITEM.test(line)) {
      const ordered = /^\s*\d/.test(line);
      const list = h(ordered ? 'ol' : 'ul', 'md-list');
      if (ordered) {
        const start = parseInt(line.trim(), 10);
        if (start > 1) list.start = start;
      }
      while (i < lines.length && LIST_ITEM.test(lines[i]) && /^\s*\d/.test(lines[i]) === ordered) {
        const li = h('li');
        appendInline(li, lines[i].replace(LIST_ITEM, ''));
        i += 1;
        // 缩进的续行接在同一项里
        while (i < lines.length && /^\s{2,}\S/.test(lines[i]) && !LIST_ITEM.test(lines[i])) {
          li.append(h('br'));
          appendInline(li, lines[i].trim());
          i += 1;
        }
        list.append(li);
      }
      target.append(list);
      continue;
    }
    const p = h('p', 'md-p');
    let first = true;
    while (i < lines.length && lines[i].trim() && (first || !isBlockStart(lines[i]))) {
      if (!first) p.append(h('br'));
      appendInline(p, lines[i]);
      first = false;
      i += 1;
    }
    target.append(p);
  }
  return target;
}

// ---------- 发送 ----------

async function postMessage(text, extra) {
  const response = await fetch('/api/messages', {
    method: 'POST',
    headers: { 'Content-Type': 'application/json' },
    body: JSON.stringify(Object.assign({ text, client_id: clientId() }, extra || {})),
  });
  let value = {};
  try { value = await response.json(); } catch (_) { /* 非 JSON 的错误页 */ }
  if (!response.ok) throw new Error(value.error || `发送失败(HTTP ${response.status})`);
  return value;
}

async function sendText(text, extra, fromInput) {
  if (!text.trim()) return false;
  try {
    await postMessage(text, extra);
    showError('');
    if (fromInput && el.input.value === text) setInput('');
    scrollToBottom();
    return true;
  } catch (error) {
    showError(error.message === 'Failed to fetch' ? '演示 IM 服务没有响应' : error.message);
    return false;
  }
}

function setInput(text) {
  el.input.value = text;
  autoSize();
  el.input.focus();
  el.input.setSelectionRange(text.length, text.length);
  updatePalette();
}

function autoSize() {
  el.input.style.height = 'auto';
  const border = el.input.offsetHeight - el.input.clientHeight;
  const height = el.input.scrollHeight + border;
  el.input.style.height = `${Math.min(height, 180)}px`;
  el.input.style.overflowY = height > 180 ? 'auto' : 'hidden';
}

// ---------- 卡片 ----------

function cardDone(msg) {
  const card = msg.card || {};
  if (msg.state === 'closed' || msg.state === 'expired') return true;
  return typeof card.expires_at_ms === 'number' && Date.now() >= card.expires_at_ms;
}

function actionCommand(action) {
  return str(action.command) || str(action.label);
}

function pressAction(msg, action, button) {
  if (typeof action.fill === 'string') { setInput(action.fill); return; }
  const command = actionCommand(action);
  if (!command) return;
  sendCardText(msg, command, str(action.id), str(action.label), button);
}

function sendCardText(msg, text, actionId, label, button) {
  if (button) {
    button.disabled = true;
    setTimeout(() => { if (!cardDone(msg)) button.disabled = false; }, 1500);
  }
  sendText(text, { card_action: { card_id: str(msg.card.id), action_id: actionId }, label });
}

function actionButton(msg, action, extraClass) {
  const style = action.style === 'primary' || action.style === 'danger' ? ` ${action.style}` : '';
  const button = h('button', `btn${style}${extraClass ? ` ${extraClass}` : ''}`, str(action.label) || actionCommand(action));
  button.type = 'button';
  button.addEventListener('click', () => pressAction(msg, action, button));
  return button;
}

function actionRow(msg, actions) {
  const row = h('div', 'actions');
  for (const action of actions) if (action && typeof action === 'object') row.append(actionButton(msg, action));
  return row;
}

function chip(text, extraClass) {
  return h('span', `chip${extraClass ? ` ${extraClass}` : ''}`, text);
}

function pageText(page) {
  if (page && typeof page === 'object' && page.total) return `${page.current}/${page.total}`;
  if (typeof page === 'number') return String(page);
  return '';
}

function renderBody(card, box) {
  if (!str(card.body)) return;
  const body = h('div', 'card-body md');
  const text = card.body.trim();
  if (card.type === 'permission' && text.startsWith('{')) {
    try {
      const pre = h('pre', 'md-pre');
      pre.append(h('code', '', JSON.stringify(JSON.parse(text), null, 2)));
      body.append(pre);
      box.append(body);
      return;
    } catch (_) { /* 不是 JSON,按 Markdown 画 */ }
  }
  box.append(renderMarkdown(card.body, body));
}

function optionButton(label, description, current) {
  const button = h('button', `opt${current ? ' current' : ''}`);
  button.type = 'button';
  const name = h('span', 'opt-label', label);
  button.append(name);
  if (current) {
    button.setAttribute('aria-current', 'true');
    name.prepend(h('span', 'tick', '✓'));
  }
  if (description) button.append(h('span', 'opt-desc', description));
  return button;
}

// 图片消息(image 卡片):ACECode 把回复里的图画成位图、压到上限以内,以 base64 整块发来。
// 只接受 PNG / JPEG 与合法的 base64 字符;点开看原尺寸。
function renderImageCard(card, box) {
  const mime = /^image\/(png|jpeg)$/.test(str(card.mime_type)) ? card.mime_type : '';
  const data = str(card.data);
  if (!mime || !data || !/^[A-Za-z0-9+/]+={0,2}$/.test(data)) {
    box.append(h('div', 'plain', str(card.fallback_text)));
    return;
  }
  const src = `data:${mime};base64,${data}`;
  const img = h('img', 'image');
  img.src = src;
  img.alt = str(card.name);
  img.addEventListener('load', () => { if (nearBottom()) scrollToBottom(); });
  img.addEventListener('click', () => openLightbox(src));
  box.append(img);
  const parts = [];
  if (Number(card.index) > 0) parts.push(`图 ${card.index}`);
  if (Number(card.width) > 0 && Number(card.height) > 0) parts.push(`${card.width}×${card.height}`);
  if (Number(card.bytes) > 0) parts.push(formatSize(Number(card.bytes)));
  if (parts.length) box.append(h('div', 'image-meta', parts.join(' · ')));
}

function openLightbox(src) {
  const layer = h('div', 'lightbox');
  const img = h('img');
  img.src = src;
  layer.append(img);
  const close = () => layer.remove();
  layer.addEventListener('click', close);
  document.addEventListener('keydown', function onKey(event) {
    if (event.key !== 'Escape') return;
    close();
    document.removeEventListener('keydown', onKey);
  });
  document.body.append(layer);
}

const CARD_RENDERERS = {
  image(msg, card, box) {
    renderImageCard(card, box);
  },
  notice(msg, card, box) {
    if (card.level === 'error') box.classList.add('error');
    renderBody(card, box);
    const actions = arr(card.actions);
    const page = pageText(card.page);
    if (actions.length || page) {
      const row = actionRow(msg, actions);
      if (page) row.prepend(chip(page, 'muted'));
      box.append(row);
    }
  },

  permission(msg, card, box) {
    renderBody(card, box);
    box.append(actionRow(msg, arr(card.actions)));
  },

  question_single(msg, card, box, chips) {
    CARD_RENDERERS.question(msg, card, box, chips, false);
  },

  question_multi(msg, card, box, chips) {
    CARD_RENDERERS.question(msg, card, box, chips, true);
  },

  question(msg, card, box, chips, multi = card.multi_select) {
    if (str(card.header) && card.header !== card.title) chips.append(chip(card.header));
    const total = Number(card.total) || 0;
    if (total > 1) chips.append(chip(`${Number(card.index) + 1 - GUESS.questionIndexBase}/${total}`, 'muted'));
    if (typeof card.expires_at_ms === 'number') {
      const countdown = chip('', 'muted countdown');
      countdown.dataset.expires = String(card.expires_at_ms);
      chips.append(countdown);
      updateCountdown(countdown);
    }
    renderBody(card, box);
    const options = arr(card.options).filter((o) => o && typeof o === 'object');
    const answer = card.answer && typeof card.answer === 'object' ? card.answer : {};
    const prefix = str(answer.prefix);
    const separator = typeof answer.separator === 'string' ? answer.separator : ',';
    let rest = arr(card.actions).filter((a) => a && typeof a === 'object');
    const list = h('div', 'options');
    if (!multi) {
      // 单选:每个选项一个按钮(找对应的 action;找不到就按「前缀 + 值」作答),其余按钮放到底部。
      for (const [index, option] of options.entries()) {
        const label = str(option.label) || str(option.value);
        const action = rest.find((a) => str(a.label) === label || (str(a.id) && str(a.id) === str(option.value)));
        if (action) rest = rest.filter((a) => a !== action);
        const button = optionButton(label, str(option.description));
        button.addEventListener('click', () => {
          if (action) pressAction(msg, action, button);
          else sendCardText(msg, prefix + str(option.value), itemActionId(option, index), label, button);
        });
        list.append(button);
      }
      box.append(list);
    } else {
      const boxes = [];
      for (const option of options) {
        const row = h('label', 'check');
        const input = h('input');
        input.type = 'checkbox';
        input.value = str(option.value) || str(option.label);
        boxes.push({ input, label: str(option.label) || input.value });
        const text = h('span', 'check-text');
        text.append(h('span', 'opt-label', str(option.label) || input.value));
        if (str(option.description)) text.append(h('span', 'opt-desc', option.description));
        row.append(input, text);
        list.append(row);
      }
      const submit = h('button', 'btn primary', '提交');
      submit.type = 'button';
      submit.disabled = true;
      list.addEventListener('change', () => { submit.disabled = cardDone(msg) || !boxes.some((b) => b.input.checked); });
      submit.addEventListener('click', () => {
        const picked = boxes.filter((b) => b.input.checked);
        if (!picked.length) return;
        sendCardText(msg, prefix + picked.map((b) => b.input.value).join(separator), GUESS.multiSelectActionId,
          picked.map((b) => b.label).join('、'), submit);
      });
      box.append(list);
      rest = [{ _submit: submit }].concat(rest);
    }
    if (card.allow_custom) {
      const form = h('form', 'custom');
      const input = h('input', 'custom-input');
      input.type = 'text';
      input.placeholder = '其他答案';
      input.setAttribute('aria-label', '其他答案');
      const go = h('button', 'btn', '发送');
      go.type = 'submit';
      form.append(input, go);
      form.addEventListener('submit', (event) => {
        event.preventDefault();
        if (!input.value.trim()) return;
        sendCardText(msg, prefix + input.value.trim(), GUESS.customAnswerActionId, input.value.trim(), go);
        input.value = '';
      });
      box.append(form);
    }
    if (rest.length) {
      const row = h('div', 'actions');
      for (const action of rest) row.append(action._submit || actionButton(msg, action));
      box.append(row);
    }
  },

  next_step(msg, card, box) {
    renderBody(card, box);  // 这一轮的总结
    if (str(card.ask)) box.append(renderMarkdown(card.ask, h('div', 'card-body md ask')));
    box.append(actionRow(msg, arr(card.actions).slice(0, 2)));
  },

  menu(msg, card, box) {
    renderBody(card, box);
    let index = 0;
    for (const group of arr(card.groups)) {
      if (!group || typeof group !== 'object') continue;
      const section = h('div', 'menu-group');
      if (str(group.title)) section.append(h('div', 'menu-title', group.title));
      for (const item of arr(group.items)) {
        if (!item || typeof item !== 'object') continue;
        const itemIndex = index++;
        const button = h('button', 'menu-item');
        button.type = 'button';
        const head = h('span', 'menu-name', str(item.name));
        if (str(item.args)) head.append(h('span', 'menu-args', ` ${item.args}`));
        button.append(head);
        if (str(item.description)) button.append(h('span', 'menu-desc', item.description));
        button.addEventListener('click', () => {
          if (typeof item.fill === 'string') setInput(item.fill);
          else if (str(item.command)) sendCardText(msg, item.command, itemActionId(item, itemIndex), str(item.name), button);
        });
        section.append(button);
      }
      box.append(section);
    }
    if (str(card.note)) box.append(h('p', 'card-note', card.note));
    if (arr(card.actions).length) box.append(actionRow(msg, arr(card.actions)));
  },

  list(msg, card, box) {
    renderBody(card, box);
    const items = h('div', 'items');
    for (const item of arr(card.items)) {
      if (!item || typeof item !== 'object') continue;
      const row = h('div', `item${item.current ? ' current' : ''}`);
      if (item.index !== undefined && item.index !== null) row.append(h('span', 'item-index', str(item.index)));
      const text = h('div', 'item-text');
      const title = h('div', 'item-title', str(item.title));
      if (item.current) title.append(chip('当前', 'accent'));
      text.append(title);
      if (str(item.subtitle)) text.append(h('div', 'item-sub', item.subtitle));
      row.append(text);
      const actions = arr(item.actions);
      if (actions.length) {
        const buttons = h('div', 'item-actions');
        for (const action of actions) if (action && typeof action === 'object') buttons.append(actionButton(msg, action, 'small'));
        row.append(buttons);
      }
      items.append(row);
    }
    box.append(items);
    const page = pageText(card.page);
    const actions = arr(card.actions);
    if (page || actions.length) {
      const row = actionRow(msg, actions);
      if (page) row.prepend(chip(page, 'muted'));
      box.append(row);
    }
  },

  choice(msg, card, box) {
    renderBody(card, box);
    const list = h('div', 'options');
    for (const [index, option] of arr(card.options).entries()) {
      if (!option || typeof option !== 'object') continue;
      const button = optionButton(str(option.label), str(option.description), Boolean(option.current));
      button.addEventListener('click', () => {
        if (typeof option.fill === 'string') setInput(option.fill);
        else if (str(option.command)) sendCardText(msg, option.command, itemActionId(option, index), str(option.label), button);
      });
      list.append(button);
    }
    box.append(list);
    if (arr(card.actions).length) box.append(actionRow(msg, arr(card.actions)));
  },

  status(msg, card, box) {
    renderBody(card, box);
    const fields = h('dl', 'fields');
    for (const field of arr(card.fields)) {
      if (!field || typeof field !== 'object') continue;
      fields.append(h('dt', '', str(field.label)), h('dd', '', str(field.value)));
    }
    box.append(fields);
  },
};

function renderCard(msg) {
  const card = msg.card && typeof msg.card === 'object' ? msg.card : {};
  const type = str(card.type);
  const render = Object.prototype.hasOwnProperty.call(CARD_RENDERERS, type) ? CARD_RENDERERS[type] : null;
  const box = h('div', `card card-${type.replace(/[^a-z_]/g, '') || 'unknown'}`);
  if (!render) {
    // 认不出的卡片类型:显示 ACECode 准备好的兜底文字。
    box.append(h('div', 'plain', str(card.fallback_text)));
    return box;
  }
  const head = h('div', 'card-head');
  if (str(card.title)) head.append(h('div', 'card-title', card.title));
  const chips = h('div', 'chips');
  if ((type === 'permission' || type === 'image') && str(card.tool)) chips.append(chip(card.tool));
  head.append(chips);
  box.append(head);
  render(msg, card, box, chips);
  if (!chips.childElementCount) chips.remove();
  if (!head.childElementCount) head.remove();
  if (cardDone(msg)) {
    box.classList.add('done');
    for (const control of box.querySelectorAll('button, input')) control.disabled = true;
    const note = str(msg.state_text) || (msg.state === 'expired' || msg.state !== 'closed' ? '已失效' : '');
    if (note) box.append(h('div', 'card-state', note));
  }
  return box;
}

function updateCountdown(node) {
  const left = Math.ceil((Number(node.dataset.expires) - Date.now()) / 1000);
  if (left <= 0) {
    node.textContent = '已超时';
    return false;
  }
  node.textContent = `${Math.floor(left / 60)}:${String(left % 60).padStart(2, '0')}`;
  return true;
}

setInterval(() => {
  for (const node of document.querySelectorAll('.countdown')) {
    if (updateCountdown(node)) continue;
    // 本地时间到了:按失效画(ACECode 随后也会发 update_card)。
    const item = node.closest('[data-id]');
    const msg = item && state.messages.get(Number(item.dataset.id));
    if (msg && !item.querySelector('.card.done')) placeMessage(msg);
  }
}, 1000);

// ---------- 消息 ----------

function renderMessage(msg) {
  const mine = msg.sender === 'me';
  const item = h('div', `msg ${mine ? 'me' : 'ace'}`);
  item.dataset.id = String(msg.id);
  if (msg.kind === 'card') {
    item.append(renderCard(msg));
  } else if (msg.kind === 'file') {
    const file = msg.file && typeof msg.file === 'object' ? msg.file : {};
    if (file.image) {
      const a = h('a', 'image-link');
      a.href = str(file.url);
      a.target = '_blank';
      a.rel = 'noopener';
      const img = h('img', 'image');
      img.src = str(file.url);
      img.alt = str(file.name);
      img.addEventListener('load', () => { if (nearBottom()) scrollToBottom(); });
      a.append(img);
      item.append(a);
    } else {
      const a = h('a', 'file-link');
      a.href = str(file.url);
      a.download = str(file.name) || 'file';
      a.append(h('span', 'file-name', str(file.name) || 'file'), h('span', 'file-size', formatSize(file.size)));
      item.append(a);
    }
  } else if (mine) {
    const bubble = h('div', 'bubble');
    if (msg.action && typeof msg.action === 'object' && str(msg.action.label)) {
      bubble.append(h('div', '', msg.action.label), h('div', 'sent-command', str(msg.text)));
    } else {
      bubble.textContent = str(msg.text);
    }
    item.append(bubble);
  } else {
    item.append(renderMarkdown(msg.text, h('div', 'bubble md')));
  }
  return item;
}

function placeMessage(msg) {
  state.messages.set(msg.id, msg);
  const node = renderMessage(msg);
  const old = state.nodes.get(msg.id);
  state.nodes.set(msg.id, node);
  if (old) {
    old.replaceWith(node);
    return;
  }
  let lo = 0;
  let hi = state.order.length;
  while (lo < hi) {
    const mid = (lo + hi) >> 1;
    if (state.order[mid] < msg.id) lo = mid + 1; else hi = mid;
  }
  state.order.splice(lo, 0, msg.id);
  const next = lo + 1 < state.order.length ? state.nodes.get(state.order[lo + 1]) : null;
  el.list.insertBefore(node, next || null);
}

function addMessage(msg) {
  const follow = nearBottom() || msg.sender === 'me';
  if (str(msg.stream_id)) {
    removeDraft(msg.stream_id);
    state.finished.add(msg.stream_id);
  }
  placeMessage(msg);
  afterChange(follow);
}

// ---------- 草稿(流式回复) ----------

function renderDraft(draft) {
  const node = h('div', `msg ace draft${draft.stalled ? ' stalled' : ''}`);
  const bubble = renderMarkdown(draft.text, h('div', 'bubble md'));
  // 光标接在最后一段文字后面,而不是另起一行。
  const last = bubble.lastElementChild;
  (last && last.matches('p, ul, ol') ? (last.matches('p') ? last : last.lastElementChild || last) : bubble)
    .append(h('span', 'caret'));
  node.append(bubble);
  if (draft.node) draft.node.replaceWith(node); else el.drafts.append(node);
  draft.node = node;
}

function removeDraft(streamId) {
  const draft = state.drafts.get(streamId);
  if (draft && draft.node) draft.node.remove();
  state.drafts.delete(streamId);
}

function applyDelta(delta) {
  const streamId = str(delta.stream_id);
  if (!streamId || state.finished.has(streamId)) return;
  const follow = nearBottom();
  let draft = state.drafts.get(streamId);
  if (!draft) {
    draft = { text: '', nextSeq: 1, length: 0, stalled: false, node: null };
    state.drafts.set(streamId, draft);
  }
  if (draft.stalled) return;
  // seq 接不上或 offset 对不上:中间有片段被丢了,停下来等最终文本。
  if (delta.seq !== draft.nextSeq || delta.offset !== draft.length) {
    draft.stalled = true;
  } else {
    draft.text += str(delta.text);
    draft.nextSeq += 1;
    draft.length += codePoints(str(delta.text));
  }
  renderDraft(draft);
  afterChange(follow);
}

function applyDiscard(data) {
  const streamId = str(data.stream_id);
  state.finished.add(streamId);
  removeDraft(streamId);
  renderEmpty();
}

// ---------- 状态栏与空白页 ----------

function renderPresence() {
  const c = state.connector;
  const name = c.name || '演示 IM';
  el.title.textContent = name;
  document.title = name;
  el.mode.hidden = !(state.serviceUp && c.online && c.plain);
  let text = 'ACECode 已连接';
  if (!state.serviceUp) text = '演示 IM 服务已断开';
  else if (!c.online) text = 'ACECode 未连接';
  else if (state.typing) text = 'ACECode 正在输入…';
  el.presence.textContent = text;
  el.dot.className = `dot${state.serviceUp && c.online ? ' online' : ''}`;
  el.input.placeholder = state.commands.length ? '发消息,输入 / 选择命令' : '发消息';
  renderEmpty();
}

function renderEmpty() {
  const empty = !state.order.length && !state.drafts.size;
  el.empty.hidden = !empty;
  if (!empty) return;
  el.empty.textContent = state.connector.online
    ? '给自己发条消息'
    : `在 ACECode 的 设置 > 集成 > 消息通道 里连接「${state.connector.name || '演示 IM'}」`;
}

// ---------- 命令补全 ----------

function paletteMatches() {
  const value = el.input.value;
  if (!state.commands.length || !value.startsWith('/') || /\s/.test(value)) return [];
  const query = value.toLowerCase();
  const first = [];
  const second = [];
  for (const command of state.commands) {
    const name = str(command.name).toLowerCase();
    const short = str(command.short).toLowerCase();
    if (name.startsWith(query) || (short && short.startsWith(query))) first.push(command);
    else if (query.length > 1 && (name.includes(query.slice(1)) || str(command.description).toLowerCase().includes(query.slice(1)))) second.push(command);
  }
  return first.concat(second);
}

function updatePalette() {
  const items = state.palette.suppressed ? [] : paletteMatches();
  state.palette.items = items;
  if (!items.length) {
    el.palette.hidden = true;
    el.input.removeAttribute('aria-activedescendant');
    return;
  }
  state.palette.active = Math.min(state.palette.active, items.length - 1);
  const rows = [];
  let group = null;
  items.forEach((command, index) => {
    if (str(command.group) && str(command.group) !== group) {
      group = str(command.group);
      rows.push(h('div', 'pal-group', group));
    }
    const row = h('div', `pal-row${index === state.palette.active ? ' active' : ''}`);
    row.id = `pal-${index}`;
    row.setAttribute('role', 'option');
    row.setAttribute('aria-selected', index === state.palette.active ? 'true' : 'false');
    const name = h('span', 'pal-name', str(command.name));
    if (str(command.args)) name.append(h('span', 'pal-args', ` ${command.args}`));
    row.append(name);
    if (str(command.short)) row.append(h('span', 'pal-short', command.short));
    if (str(command.description)) row.append(h('span', 'pal-desc', command.description));
    row.addEventListener('mousedown', (event) => event.preventDefault());
    row.addEventListener('click', () => pickCommand(command, 'enter'));
    rows.push(row);
  });
  el.palette.replaceChildren(...rows);
  el.palette.hidden = false;
  el.input.setAttribute('aria-activedescendant', `pal-${state.palette.active}`);
  const active = el.palette.querySelector('.pal-row.active');
  if (active) active.scrollIntoView({ block: 'nearest' });
}

function pickCommand(command, how) {
  el.palette.hidden = true;
  if (typeof command.fill === 'string' && command.fill) { setInput(command.fill); return; }
  const text = str(command.command) || str(command.name);
  // Tab 只补全到输入框;Enter 或点击直接发送(发不出去时把原来的字放回去)。
  if (how === 'tab') {
    setInput(text);
    return;
  }
  const previous = el.input.value;
  setInput('');
  sendText(text, null, false).then((ok) => { if (!ok && !el.input.value) setInput(previous); });
}

// ---------- 输入框 ----------

el.input.addEventListener('input', () => {
  state.palette.suppressed = false;
  state.palette.active = 0;
  autoSize();
  updatePalette();
});

el.input.addEventListener('keydown', (event) => {
  if (event.isComposing || event.keyCode === 229) return; // 输入法选字中
  const open = !el.palette.hidden && state.palette.items.length > 0;
  if (open) {
    const count = state.palette.items.length;
    if (event.key === 'ArrowDown' || event.key === 'ArrowUp') {
      event.preventDefault();
      state.palette.active = (state.palette.active + (event.key === 'ArrowDown' ? 1 : count - 1)) % count;
      updatePalette();
      return;
    }
    if ((event.key === 'Enter' && !event.shiftKey) || event.key === 'Tab') {
      event.preventDefault();
      pickCommand(state.palette.items[state.palette.active], event.key === 'Tab' ? 'tab' : 'enter');
      return;
    }
    if (event.key === 'Escape') {
      event.preventDefault();
      state.palette.suppressed = true;
      updatePalette();
      return;
    }
  }
  if (event.key === 'Enter' && !event.shiftKey) {
    event.preventDefault();
    submitInput();
  }
});

el.input.addEventListener('blur', () => { el.palette.hidden = true; });
el.input.addEventListener('focus', updatePalette);

let submitting = false;
async function submitInput() {
  const text = el.input.value;
  if (!text.trim() || submitting) return;
  submitting = true;
  el.send.disabled = true;
  try {
    await sendText(text, null, true);
  } finally {
    submitting = false;
    el.send.disabled = false;
  }
}

el.form.addEventListener('submit', (event) => {
  event.preventDefault();
  submitInput();
});

el.scroller.addEventListener('scroll', () => { if (nearBottom()) el.jump.hidden = true; });
el.jump.addEventListener('click', scrollToBottom);

el.older.addEventListener('click', async () => {
  if (!state.order.length) return;
  el.older.disabled = true;
  try {
    const response = await fetch(`/api/history?before=${state.order[0]}&limit=100`);
    const value = await response.json();
    if (!response.ok) throw new Error(value.error || '读取失败');
    const height = el.scroller.scrollHeight;
    for (const msg of value.messages) placeMessage(msg);
    el.scroller.scrollTop += el.scroller.scrollHeight - height;
    state.hasMore = value.has_more;
    el.older.hidden = !state.hasMore;
  } catch (error) {
    showError(error.message);
  } finally {
    el.older.disabled = false;
  }
});

// ---------- 事件流 ----------

function applySnapshot(snapshot) {
  state.serviceUp = true;
  state.messages.clear();
  state.nodes.clear();
  state.order = [];
  for (const draft of state.drafts.values()) if (draft.node) draft.node.remove();
  state.drafts.clear();
  el.list.replaceChildren();
  for (const msg of arr(snapshot.messages)) {
    placeMessage(msg);
    if (str(msg.stream_id)) state.finished.add(msg.stream_id);
  }
  for (const d of arr(snapshot.drafts)) {
    const draft = { text: str(d.text), nextSeq: d.next_seq, length: d.length, stalled: Boolean(d.stalled), node: null };
    state.drafts.set(d.stream_id, draft);
    renderDraft(draft);
  }
  state.commands = arr(snapshot.commands);
  state.connector = snapshot.connector || state.connector;
  state.typing = Boolean(snapshot.typing);
  state.hasMore = Boolean(snapshot.has_more);
  el.older.hidden = !state.hasMore;
  renderPresence();
  scrollToBottom();
}

function connect() {
  const source = new EventSource('/api/events');
  const on = (name, handler) => source.addEventListener(name, (event) => {
    let data;
    try { data = JSON.parse(event.data); } catch (_) { return; }
    handler(data);
  });
  on('snapshot', applySnapshot);
  on('message', addMessage);
  on('delta', applyDelta);
  on('discard', applyDiscard);
  on('card_update', (update) => {
    const msg = state.messages.get(update.id);
    if (!msg) return;
    msg.state = update.state;
    msg.state_text = update.state_text;
    placeMessage(msg);
  });
  on('commands', (data) => { state.commands = arr(data.commands); renderPresence(); updatePalette(); });
  on('connector', (data) => {
    state.connector = data;
    if (!data.online) state.typing = false;
    renderPresence();
  });
  on('typing', (data) => { state.typing = Boolean(data.on); renderPresence(); });
  source.addEventListener('error', () => {
    if (source.readyState !== EventSource.OPEN) {
      state.serviceUp = false;
      renderPresence();
    }
  });
}

renderPresence();
connect();
el.input.focus();
