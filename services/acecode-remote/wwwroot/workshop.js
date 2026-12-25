'use strict';
(() => {
  const $ = (id) => document.getElementById(id);
  const icons = {
    upload: 'M12 16V3m-5 5 5-5 5 5M4 16v4h16v-4', download: 'M12 3v13m-5-5 5 5 5-5M4 17v4h16v-4',
    search: 'M21 21l-5-5M19 10a9 9 0 1 1-18 0 9 9 0 0 1 18 0', close: 'm6 6 12 12M6 18 18 6',
    check: 'm5 12 4 4L19 6', refresh: 'M20 7v5h-5M4 17v-5h5M5 8a8 8 0 0 1 13-3l2 2M4 17l2 2a8 8 0 0 0 13-3',
    moon: 'M20 15a9 9 0 0 1-11-11A9 9 0 1 0 20 15Z', sun: 'M12 3V1m0 22v-2M3 12H1m22 0h-2M4.2 4.2l1.4 1.4m12.8 12.8 1.4 1.4M4.2 19.8l1.4-1.4M18.4 5.6l1.4-1.4M17 12a5 5 0 1 1-10 0 5 5 0 0 1 10 0',
    palette: 'M12 3a9 9 0 1 0 0 18h1a2 2 0 0 0 0-4h-1a2 2 0 0 1 0-4h6a3 3 0 0 0 3-3c0-4-5-7-9-7Zm-5 7h.01M10 7h.01M15 7h.01M6 14h.01',
    lock: 'M6 10V7a6 6 0 0 1 12 0v3M4 10h16v12H4V10Zm8 5v3', alert: 'm12 3 10 18H2L12 3Zm0 6v5m0 3v.01',
    puzzle: 'M9 4a2 2 0 1 1 4 0v1h5v5h-1a2 2 0 1 0 0 4h1v5h-5v-1a2 2 0 1 0-4 0v1H4v-5h1a2 2 0 1 0 0-4H4V5h5V4Z', copy: 'M9 9h11v11H9V9Zm-4 6H4V4h11v1',
  };
  function icon(name) { const node = document.createElementNS('http://www.w3.org/2000/svg', 'svg'); node.setAttribute('viewBox', '0 0 24 24'); node.setAttribute('aria-hidden', 'true'); const path = document.createElementNS(node.namespaceURI, 'path'); path.setAttribute('d', icons[name] || icons.palette); node.append(path); return node; }
  document.querySelectorAll('[data-icon]').forEach((node) => node.append(icon(node.dataset.icon)));
  const adminPage = location.pathname.endsWith('/admin');
  const base = new URL('./', location.href);
  const state = { mode: 'all', status: 'approved', page: 1, total: 0, items: [], authenticated: false, selected: null, requiresApproval: false,
    section: 'themes', pluginStatus: 'approved', selectedPlugin: null };
  const componentNames = [['skills', '技能'], ['commands', '命令'], ['hooks', '钩子'], ['mcp', 'MCP 服务器'], ['effects', '特效'], ['agents', '子代理']];
  let pluginRequest, copyTimer;
  const statuses = { pending: '待审核', approved: '已公开', rejected: '已下架' };
  let listRequest, searchTimer, toastTimer, uploadRequest, selectedFile, selectedTheme, uploadPhase = '', selectionRevision = 0;
  // 上传进度写到哪几个元素、当前是第几次选择:主题和插件各一份,共用同一个 upload()。
  const themeProgress = { bar: 'upload-progress', percent: 'upload-percent', label: 'upload-progress-label', checking: '正在校验主题包…', saving: '正在保存主题…', revision: () => selectionRevision, hold: (xhr) => { uploadRequest = xhr; } };
  const pluginUpload = { file: null, plugin: null, phase: '', revision: 0, request: null };
  const pluginProgress = { bar: 'plugin-upload-progress', percent: 'plugin-upload-percent', label: 'plugin-upload-progress-label', checking: '正在校验插件包…', saving: '正在保存插件…', revision: () => pluginUpload.revision, hold: (xhr) => { pluginUpload.request = xhr; } };
  function element(tag, className, text) { const node = document.createElement(tag); if (className) node.className = className; if (text != null) node.textContent = text; return node; }
  function show(id, visible) { $(id).hidden = !visible; }
  function publicationMode(required) {
    state.requiresApproval = required === true;
    document.querySelector('[data-status="pending"]').hidden = !state.requiresApproval;
    $('upload-submit').textContent = state.requiresApproval ? '提交审核' : '发布主题';
    show('upload-policy', state.requiresApproval && $('upload-success').hidden);
    // 插件上传与主题共用同一个开关。
    document.querySelector('[data-plugin-status="pending"]').hidden = !state.requiresApproval;
    $('plugin-upload-submit').textContent = state.requiresApproval ? '提交审核' : '发布插件';
    show('plugin-upload-policy', state.requiresApproval && $('plugin-upload-success').hidden);
  }
  function error(id, message) { $(id).textContent = message || ''; show(id, !!message); }
  function toast(message) { clearTimeout(toastTimer); $('toast').textContent = message; show('toast', true); toastTimer = setTimeout(() => show('toast', false), 5000); }
  function size(bytes) { return bytes < 1048576 ? `${Math.ceil(bytes / 1024)} KB` : `${(bytes / 1048576).toFixed(1)} MB`; }
  function meta(theme) { return `${theme.mode === 'dark' ? '深色主题' : '浅色主题'} · v${theme.version} · ${size(theme.bytes)}`; }
  async function request(route, options = {}) {
    const response = await fetch(new URL(route, base), { credentials: 'same-origin', ...options, headers: { 'X-Workshop-Request': '1', ...(options.headers || {}) } });
    const value = await response.json().catch(() => ({}));
    if (!response.ok) { const exception = new Error(value.message || `请求失败（${response.status}），请重试。`); exception.status = response.status; throw exception; }
    return value;
  }
  function swatches(container, theme, all = false) {
    container.replaceChildren();
    const colors = all ? ['accent', 'bg', 'surface', 'fg', 'send-bg', 'ok', 'warn', 'danger'].map((key) => [key, theme.colors[key]]) : theme.swatches.map((color) => ['', color]);
    for (const [name, color] of colors) { const node = element('span', 'swatch'); node.style.backgroundColor = color; node.title = `${name ? `${name} · ` : ''}${color}`; node.setAttribute('aria-label', node.title); container.append(node); }
  }
  function details(container, theme) {
    container.replaceChildren();
    for (const [label, value, color] of [
      ['ACECode 图标', theme.appearance.logo_color || '原始配色', theme.appearance.logo_color],
      ['首页标题', theme.appearance.home_title_color || theme.colors.fg, theme.appearance.home_title_color || theme.colors.fg],
      ['背景通顶', theme.appearance.extend_to_titlebar ? '开启' : '关闭'],
    ]) { const dd = element('dd', '', value); if (color) { const swatch = element('span', 'swatch'); swatch.style.backgroundColor = color; dd.prepend(swatch); } container.append(element('dt', '', label), dd); }
  }
  function card(theme) {
    const article = element('article', 'theme-card');
    const preview = element('button', 'card-image-button'); preview.type = 'button'; preview.setAttribute('aria-label', `预览 ${theme.name}`); preview.addEventListener('click', () => openPreview(theme));
    const image = element('img', 'card-image'); image.src = theme.thumbnail_url; image.alt = `${theme.name}预览`; image.loading = 'lazy';
    image.addEventListener('error', () => { image.src = new URL(`assets/acecode-${theme.mode}.png`, base).href; }, { once: true });
    const badge = element('span', 'mode-badge', theme.mode === 'dark' ? '深色' : '浅色'); badge.prepend(icon(theme.mode === 'dark' ? 'moon' : 'sun')); preview.append(image, badge);
    const content = element('div', 'card-content'), heading = element('div', 'card-heading'), title = element('h3', '', theme.name); title.title = theme.name;
    heading.append(title, element('span', 'version', `v${theme.version}`)); content.append(heading);
    if (adminPage) content.append(element('p', 'card-status', statuses[theme.status]));
    const bottom = element('div', 'card-bottom'), colors = element('div', 'swatches'), actions = element('div', 'card-actions'); swatches(colors, theme);
    const inspect = element('button', '', '预览'); inspect.type = 'button'; inspect.addEventListener('click', () => openPreview(theme)); actions.append(inspect);
    if (!adminPage) { const download = element('a', 'button primary', '下载主题'); download.href = theme.download_url; download.download = ''; download.prepend(icon('download')); actions.append(download); }
    bottom.append(colors, actions); content.append(bottom); article.append(preview, content); return article;
  }
  async function load() {
    listRequest?.abort(); listRequest = new AbortController(); const current = listRequest;
    $('theme-grid').setAttribute('aria-busy', 'true'); $('result-count').textContent = '正在读取主题…'; show('load-error', false); show('empty', false);
    $('previous').disabled = $('next').disabled = true;
    const params = new URLSearchParams({ q: $('search').value.trim(), mode: state.mode, sort: $('sort').value, page: state.page, status: state.status });
    try {
      const result = await request(`${adminPage ? 'api/admin/themes' : 'api/themes'}?${params}`, { signal: current.signal });
      if (current !== listRequest) return;
      publicationMode(result.requires_approval);
      state.items = result.themes; state.total = result.total; state.page = Math.max(1, result.page);
      if (state.page > 1 && !result.themes.length) { state.page = 1; return load(); }
      $('theme-grid').replaceChildren(...state.items.map(card)); $('result-count').textContent = `${result.total} 个${adminPage ? statuses[state.status] : '公开'}主题`;
      const filtered = !!$('search').value.trim() || state.mode !== 'all';
      $('empty-title').textContent = filtered ? '没有找到匹配的主题' : adminPage ? `暂无${statuses[state.status]}主题` : '还没有公开主题';
      $('empty-copy').textContent = filtered ? '换个关键词，或切换色系再看看。' : '';
      show('empty-copy', filtered);
      show('empty', !state.items.length); show('empty-upload', !adminPage && !filtered); show('pagination', result.total > 24);
      $('previous').disabled = state.page <= 1; $('next').disabled = state.page * 24 >= result.total; $('page-number').textContent = `${state.page} / ${Math.max(1, Math.ceil(result.total / 24))}`;
    } catch (exception) {
      if (exception.name === 'AbortError') return;
      if (exception.status === 401 && adminPage) { state.authenticated = false; renderAdmin(); return; }
      $('theme-grid').replaceChildren(); show('pagination', false); show('load-error', true); $('load-error-message').textContent = exception.message; $('result-count').textContent = '读取失败';
    } finally { if (current === listRequest) $('theme-grid').setAttribute('aria-busy', 'false'); }
  }
  function sectionFromHash() { return location.hash === '#plugins' ? 'plugins' : 'themes'; }
  function applySection(section) {
    state.section = section; const plugins = section === 'plugins';
    document.querySelectorAll('[data-section]').forEach((link) => { if (link.dataset.section === section) link.setAttribute('aria-current', 'page'); else link.removeAttribute('aria-current'); });
    const title = adminPage ? (plugins ? '插件管理' : '主题管理') : (plugins ? '插件市场' : '主题工坊');
    $('page-title').textContent = title; document.title = `${title} · ACECode`;
    show('upload-open', !adminPage); $('upload-open-label').textContent = plugins ? '上传插件' : '上传主题';
  }
  function setSection(section) {
    applySection(section);
    if (adminPage) { renderAdmin(); return; }
    show('catalogue', section === 'themes'); show('plugin-catalogue', section === 'plugins');
    void (section === 'plugins' ? loadPlugins() : load());
  }
  function pluginComponents(plugin) { return componentNames.map(([key, label]) => [label, plugin.components?.[key] || []]).filter(([, items]) => items.length); }
  function pluginMeta(plugin) { return [`v${plugin.version}`, plugin.author, plugin.license, size(plugin.bytes)].filter(Boolean).join(' · '); }
  // 审核时最要紧的一条:这份包与已公开的某个插件同名,批准后会顶替它在目录里的位置。
  function sameNameNote(plugin) { return adminPage && plugin.public_version ? `与已公开的 v${plugin.public_version} 同名` : ''; }
  function pluginDetails(list, plugin) {
    list.replaceChildren();
    // 显示名称可以随便起;安装、更新和同名判断认的是 plugin.json 里的 name。
    if (plugin.display_name !== plugin.name) list.append(element('dt', '', '插件名'), element('dd', '', plugin.name));
    if (sameNameNote(plugin)) list.append(element('dt', '', '同名插件'), element('dd', '', plugin.supersedes && plugin.status !== 'approved' ? `已公开 v${plugin.public_version}，批准后目录改为提供这份包` : `目录当前提供 v${plugin.public_version}`));
    for (const [label, items] of pluginComponents(plugin)) list.append(element('dt', '', label), element('dd', '', items.join('、')));
    if (plugin.homepage) { const dd = element('dd'), link = element('a', '', plugin.homepage); link.href = plugin.homepage; link.target = '_blank'; link.rel = 'noopener noreferrer'; dd.append(link); list.append(element('dt', '', '主页'), dd); }
    list.append(element('dt', '', 'SHA-256'), element('dd', 'hash', plugin.sha256));
  }
  function pluginCard(plugin) {
    const article = element('article', 'plugin-card'), head = element('div', 'plugin-card-head'), mark = element('span', 'plugin-mark'); mark.append(icon('puzzle'));
    if (plugin.icon_url) {
      const image = element('img');
      image.alt = '';
      image.addEventListener('load', () => mark.replaceChildren(image));
      image.src = plugin.icon_url;
    }
    const titles = element('div', 'plugin-titles'), heading = element('div', 'card-heading'), title = element('h3', '', plugin.display_name); title.title = plugin.display_name;
    heading.append(title, element('span', 'version', `v${plugin.version}`)); titles.append(heading, element('p', 'muted', [plugin.author, plugin.license].filter(Boolean).join(' · ')));
    head.append(mark, titles); article.append(head, element('p', 'plugin-description', plugin.description));
    if (adminPage) article.append(element('p', 'card-status', [statuses[plugin.status], sameNameNote(plugin)].filter(Boolean).join(' · ')));
    const bottom = element('div', 'card-bottom'), chips = element('div', 'chips'), actions = element('div', 'card-actions');
    for (const [label, items] of pluginComponents(plugin)) chips.append(element('span', 'chip', `${label} ${items.length}`));
    const inspect = element('button', '', '详情'); inspect.type = 'button'; inspect.addEventListener('click', () => openPlugin(plugin)); actions.append(inspect);
    if (!adminPage) { const download = element('a', 'button primary', '下载插件'); download.href = plugin.download_url; download.download = ''; download.prepend(icon('download')); actions.append(download); }
    bottom.append(chips, actions); article.append(bottom); return article;
  }
  async function loadPlugins() {
    pluginRequest?.abort(); pluginRequest = new AbortController(); const current = pluginRequest;
    $('plugin-grid').setAttribute('aria-busy', 'true'); $('plugin-count').textContent = '正在读取插件…'; show('plugin-error', false); show('plugin-empty', false);
    try {
      const result = await request(adminPage ? `api/admin/plugins?${new URLSearchParams({ status: state.pluginStatus })}` : 'api/plugins', { signal: current.signal });
      if (current !== pluginRequest) return;
      publicationMode(result.requires_approval);
      $('plugin-grid').replaceChildren(...result.plugins.map(pluginCard));
      $('plugin-count').textContent = `${result.total} 个${adminPage ? statuses[state.pluginStatus] : '公开'}插件`;
      $('plugin-empty-title').textContent = adminPage ? `暂无${statuses[state.pluginStatus]}插件` : '还没有公开插件';
      show('plugin-empty', !result.plugins.length); show('plugin-empty-upload', !adminPage);
    } catch (exception) {
      if (exception.name === 'AbortError') return;
      if (exception.status === 401 && adminPage) { state.authenticated = false; renderAdmin(); return; }
      $('plugin-grid').replaceChildren(); show('plugin-error', true); $('plugin-error-message').textContent = exception.message; $('plugin-count').textContent = '读取失败';
    } finally { if (current === pluginRequest) $('plugin-grid').setAttribute('aria-busy', 'false'); }
  }
  function openPlugin(plugin) {
    state.selectedPlugin = plugin; error('plugin-review-error', '');
    $('plugin-title').textContent = plugin.display_name;
    $('plugin-meta').textContent = pluginMeta(plugin);
    $('plugin-description').textContent = plugin.description; show('plugin-description', !!plugin.description);
    pluginDetails($('plugin-details'), plugin);
    $('plugin-command').textContent = `acecode plugin add ${plugin.name}-${plugin.version}.zip --sha256 ${plugin.sha256}`;
    // 管理员审核前要能把包下载下来看;管理页里「公开」才是主按钮。
    $('plugin-download').href = plugin.download_url; $('plugin-download').classList.toggle('primary', !adminPage);
    show('plugin-approve', adminPage && plugin.status !== 'approved'); show('plugin-reject', adminPage && plugin.status !== 'rejected');
    $('plugin-reject').textContent = plugin.status === 'pending' ? '拒绝' : '下架';
    $('plugin-status').textContent = adminPage ? statuses[plugin.status] : ''; show('plugin-status', adminPage);
    $('plugin-dialog').showModal();
  }
  // 非 https 页面没有剪贴板接口:退回为选中命令,让用户自己复制。
  async function copyCommand() {
    const button = $('plugin-copy');
    try {
      await navigator.clipboard.writeText($('plugin-command').textContent);
      clearTimeout(copyTimer); button.replaceChildren(icon('check')); button.setAttribute('aria-label', '已复制');
      copyTimer = setTimeout(() => { button.replaceChildren(icon('copy')); button.setAttribute('aria-label', '复制安装命令'); }, 1500);
    } catch {
      const range = document.createRange(); range.selectNodeContents($('plugin-command'));
      const selection = getSelection(); selection.removeAllRanges(); selection.addRange(range);
    }
  }
  async function moderatePlugin(action) {
    const plugin = state.selectedPlugin; if (!plugin) return;
    $('plugin-approve').disabled = $('plugin-reject').disabled = true; error('plugin-review-error', '');
    try { await request(`api/admin/plugins/${plugin.key}/${action}`, { method: 'POST' }); $('plugin-dialog').close(); toast(action === 'approve' ? '插件已公开' : plugin.status === 'pending' ? '插件已拒绝' : '插件已下架'); await loadPlugins(); }
    catch (exception) { error('plugin-review-error', exception.message); }
    finally { $('plugin-approve').disabled = $('plugin-reject').disabled = false; }
  }
  function openPreview(theme) {
    state.selected = theme; $('preview-title').textContent = theme.name; $('preview-meta').textContent = meta(theme); error('review-error', '');
    setPreview('theme'); swatches($('preview-swatches'), theme, true); details($('preview-details'), theme);
    $('preview-download').href = theme.download_url; show('preview-download', !adminPage); show('approve', adminPage && theme.status !== 'approved'); show('reject', adminPage && theme.status !== 'rejected');
    $('preview-status').textContent = adminPage ? statuses[theme.status] : ''; show('preview-status', adminPage); $('preview-dialog').showModal();
  }
  function setPreview(kind) {
    const theme = state.selected; if (!theme) return;
    document.querySelectorAll('[data-preview]').forEach((button) => button.setAttribute('aria-pressed', String(button.dataset.preview === kind)));
    $('preview-image').src = kind === 'template' ? new URL(`assets/acecode-${theme.mode}.png`, base).href : theme.thumbnail_url;
    $('preview-image').alt = kind === 'template' ? `ACECode ${theme.mode === 'dark' ? '深色' : '浅色'}基础模板` : `${theme.name}主题预览`;
  }
  async function moderate(action) {
    if (!state.selected) return;
    $('approve').disabled = $('reject').disabled = true; error('review-error', '');
    try { await request(`api/admin/themes/${state.selected.key}/${action}`, { method: 'POST' }); $('preview-dialog').close(); toast(action === 'approve' ? '主题已公开' : '主题已下架'); await load(); }
    catch (exception) { error('review-error', exception.message); }
    finally { $('approve').disabled = $('reject').disabled = false; }
  }
  function upload(route, file, revision, ui = themeProgress) {
    return new Promise((resolve, reject) => {
      const xhr = new XMLHttpRequest(); ui.hold(xhr); xhr.open('POST', new URL(route, base)); xhr.responseType = 'json'; xhr.timeout = 120000; xhr.setRequestHeader('X-Workshop-Request', '1');
      xhr.upload.addEventListener('progress', (event) => { if (revision !== ui.revision()) return; if (event.lengthComputable) { const percent = Math.floor(event.loaded / event.total * 100); $(ui.bar).value = percent; $(ui.percent).textContent = `${percent}%`; if (percent === 100) { $(ui.bar).removeAttribute('value'); $(ui.label).textContent = route.endsWith('preview') ? ui.checking : ui.saving; } } });
      xhr.onload = () => xhr.status >= 200 && xhr.status < 300 ? resolve(xhr.response) : reject(new Error(xhr.response?.message || `上传失败（${xhr.status}），请重试。`));
      xhr.onerror = () => reject(new Error('网络连接中断，请重新上传。')); xhr.ontimeout = () => reject(new Error('上传超时，请检查网络后重试。')); xhr.onabort = () => reject(new DOMException('已取消', 'AbortError'));
      const form = new FormData(); form.append('file', file); xhr.send(form);
    });
  }
  function setBusy(phase) {
    uploadPhase = phase; const busy = !!phase;
    $('upload-submit').disabled = busy || !selectedTheme; $('change-file').disabled = $('dropzone').disabled = busy;
    $('upload-cancel').textContent = phase === 'inspect' ? '取消读取' : phase === 'submit' ? '正在提交…' : '取消';
    $('upload-cancel').disabled = phase === 'submit'; $('upload-dialog').querySelector('.close-dialog').disabled = phase === 'submit';
    show('upload-progress-row', busy); $('upload-progress').removeAttribute('value'); $('upload-percent').textContent = '';
    $('upload-progress-label').textContent = phase === 'submit' ? '正在上传主题…' : '正在读取主题包…';
  }
  function openUpload() {
    selectedFile = null; selectedTheme = null; ++selectionRevision; $('theme-file').value = ''; error('upload-error', ''); setBusy('');
    ['upload-preview', 'upload-file-row', 'upload-success'].forEach((id) => show(id, false)); ['dropzone', 'upload-policy', 'upload-submit'].forEach((id) => show(id, true));
    show('upload-policy', state.requiresApproval);
    $('upload-dialog').showModal();
  }
  async function selectFile(file) {
    if (!file || uploadPhase === 'submit') return;
    uploadRequest?.abort(); const revision = ++selectionRevision; selectedFile = file; selectedTheme = null; error('upload-error', ''); show('upload-preview', false);
    if (!/\.zip$/i.test(file.name) || !file.size || file.size > 16 * 1024 * 1024) { setBusy(''); error('upload-error', '请选择不超过 16 MB 的完整主题 ZIP。'); return; }
    $('upload-filename').textContent = file.name; show('upload-file-row', true); show('dropzone', false); setBusy('inspect');
    try {
      const result = await upload('api/preview', file, revision); if (revision !== selectionRevision) return;
      selectedTheme = result.theme; $('upload-thumbnail').src = selectedTheme.thumbnail_url; $('upload-name').textContent = selectedTheme.name; $('upload-meta').textContent = meta(selectedTheme);
      swatches($('upload-swatches'), selectedTheme, true); details($('upload-details'), selectedTheme); show('upload-preview', true);
    } catch (exception) { if (exception.name !== 'AbortError' && revision === selectionRevision) error('upload-error', exception.message); }
    finally { if (revision === selectionRevision) setBusy(''); }
  }
  async function submit() {
    if (!selectedTheme || !selectedFile || uploadPhase) return;
    setBusy('submit'); error('upload-error', '');
    try {
      const result = await upload('api/themes', selectedFile, selectionRevision);
      ['upload-preview', 'upload-file-row', 'upload-policy', 'upload-submit'].forEach((id) => show(id, false)); show('upload-success', true);
      $('upload-success').querySelector('h3').textContent = result.status === 'approved' ? '已发布' : result.status === 'rejected' ? '该版本已下架' : '已提交，等待审核';
      const recovery = $('upload-success').querySelector('p');
      recovery.textContent = result.status === 'rejected' ? '请修改主题并更新版本号后重新发布。' : '';
      recovery.hidden = result.status !== 'rejected';
      await load();
    } catch (exception) { error('upload-error', exception.message); }
    finally { setBusy(''); if (!$('upload-success').hidden) $('upload-cancel').textContent = '完成'; }
  }
  function closeUpload(event) { if (uploadPhase === 'submit') { event?.preventDefault(); return; } ++selectionRevision; uploadRequest?.abort(); $('upload-dialog').close(); }
  // 插件上传:流程与主题相同(选文件 → 服务端校验并预览 → 提交),是否要等管理员审核也跟主题走同一个开关。
  function setPluginBusy(phase) {
    pluginUpload.phase = phase; const busy = !!phase;
    $('plugin-upload-submit').disabled = busy || !pluginUpload.plugin; $('plugin-change-file').disabled = $('plugin-dropzone').disabled = busy;
    $('plugin-upload-cancel').textContent = phase === 'inspect' ? '取消读取' : phase === 'submit' ? '正在提交…' : '取消';
    $('plugin-upload-cancel').disabled = phase === 'submit'; $('plugin-upload-dialog').querySelector('.close-dialog').disabled = phase === 'submit';
    show('plugin-upload-progress-row', busy); $('plugin-upload-progress').removeAttribute('value'); $('plugin-upload-percent').textContent = '';
    $('plugin-upload-progress-label').textContent = phase === 'submit' ? '正在上传插件…' : '正在读取插件包…';
  }
  function openPluginUpload() {
    pluginUpload.file = pluginUpload.plugin = null; ++pluginUpload.revision; $('plugin-file').value = ''; error('plugin-upload-error', ''); setPluginBusy('');
    ['plugin-upload-preview', 'plugin-upload-file-row', 'plugin-upload-success'].forEach((id) => show(id, false)); ['plugin-dropzone', 'plugin-upload-policy', 'plugin-upload-submit'].forEach((id) => show(id, true));
    show('plugin-upload-policy', state.requiresApproval);
    $('plugin-upload-dialog').showModal();
  }
  async function selectPluginFile(file) {
    if (!file || pluginUpload.phase === 'submit') return;
    pluginUpload.request?.abort(); const revision = ++pluginUpload.revision; pluginUpload.file = file; pluginUpload.plugin = null; error('plugin-upload-error', ''); show('plugin-upload-preview', false);
    if (!/\.zip$/i.test(file.name) || !file.size || file.size > 16 * 1024 * 1024) { setPluginBusy(''); error('plugin-upload-error', '请选择不超过 16 MB 的插件 ZIP。'); return; }
    $('plugin-upload-filename').textContent = file.name; show('plugin-upload-file-row', true); show('plugin-dropzone', false); setPluginBusy('inspect');
    try {
      const result = await upload('api/plugins/preview', file, revision, pluginProgress); if (revision !== pluginUpload.revision) return;
      const plugin = pluginUpload.plugin = result.plugin; $('plugin-upload-name').textContent = plugin.display_name; $('plugin-upload-meta').textContent = pluginMeta(plugin);
      $('plugin-upload-description').textContent = plugin.description; show('plugin-upload-description', !!plugin.description); pluginDetails($('plugin-upload-details'), plugin); show('plugin-upload-preview', true);
    } catch (exception) { if (exception.name !== 'AbortError' && revision === pluginUpload.revision) error('plugin-upload-error', exception.message); }
    finally { if (revision === pluginUpload.revision) setPluginBusy(''); }
  }
  async function submitPlugin() {
    if (!pluginUpload.plugin || !pluginUpload.file || pluginUpload.phase) return;
    setPluginBusy('submit'); error('plugin-upload-error', '');
    try {
      const result = await upload('api/plugins', pluginUpload.file, pluginUpload.revision, pluginProgress);
      ['plugin-upload-preview', 'plugin-upload-file-row', 'plugin-upload-policy', 'plugin-upload-submit'].forEach((id) => show(id, false)); show('plugin-upload-success', true);
      $('plugin-upload-success').querySelector('h3').textContent = result.status === 'approved' ? (result.duplicate ? '该版本已公开' : '已发布') : result.status === 'rejected' ? '该版本已下架' : '已提交，等待审核';
      const recovery = $('plugin-upload-success').querySelector('p');
      recovery.textContent = result.status === 'rejected' ? '请修改插件并增加版本号后重新上传。' : '';
      recovery.hidden = result.status !== 'rejected';
      await loadPlugins();
    } catch (exception) { error('plugin-upload-error', exception.message); }
    finally { setPluginBusy(''); if (!$('plugin-upload-success').hidden) $('plugin-upload-cancel').textContent = '完成'; }
  }
  function closePluginUpload(event) { if (pluginUpload.phase === 'submit') { event?.preventDefault(); return; } ++pluginUpload.revision; pluginUpload.request?.abort(); $('plugin-upload-dialog').close(); }
  function renderAdmin() {
    const plugins = state.section === 'plugins';
    show('login-panel', !state.authenticated); show('catalogue', state.authenticated && !plugins); show('plugin-catalogue', state.authenticated && plugins); show('logout', state.authenticated);
    if (state.authenticated) void (plugins ? loadPlugins() : load());
  }
  $('upload-open').onclick = () => (state.section === 'plugins' ? openPluginUpload : openUpload)(); $('empty-upload').onclick = openUpload; $('plugin-empty-upload').onclick = openPluginUpload;
  $('plugin-dropzone').onclick = $('plugin-change-file').onclick = () => $('plugin-file').click(); $('plugin-file').onchange = (event) => { const file = event.target.files[0]; event.target.value = ''; if (file) void selectPluginFile(file); };
  $('plugin-dropzone').ondragover = (event) => { event.preventDefault(); $('plugin-dropzone').classList.add('dragging'); }; $('plugin-dropzone').ondragleave = () => $('plugin-dropzone').classList.remove('dragging');
  $('plugin-dropzone').ondrop = (event) => { event.preventDefault(); $('plugin-dropzone').classList.remove('dragging'); if (!pluginUpload.phase) void selectPluginFile(event.dataTransfer.files[0]); };
  $('plugin-upload-submit').onclick = () => void submitPlugin(); $('plugin-upload-cancel').onclick = closePluginUpload; $('plugin-upload-dialog').addEventListener('cancel', closePluginUpload); $('plugin-upload-dialog').querySelector('.close-dialog').onclick = closePluginUpload;
  $('dropzone').onclick = $('change-file').onclick = () => $('theme-file').click(); $('theme-file').onchange = (event) => { const file = event.target.files[0]; event.target.value = ''; if (file) void selectFile(file); };
  $('dropzone').ondragover = (event) => { event.preventDefault(); $('dropzone').classList.add('dragging'); }; $('dropzone').ondragleave = () => $('dropzone').classList.remove('dragging');
  $('dropzone').ondrop = (event) => { event.preventDefault(); $('dropzone').classList.remove('dragging'); if (!uploadPhase) void selectFile(event.dataTransfer.files[0]); };
  $('upload-submit').onclick = () => void submit(); $('upload-cancel').onclick = closeUpload; $('upload-dialog').addEventListener('cancel', closeUpload); $('upload-dialog').querySelector('.close-dialog').onclick = closeUpload;
  $('preview-dialog').querySelector('.close-dialog').onclick = () => $('preview-dialog').close();
  $('plugin-dialog').querySelector('.close-dialog').onclick = () => $('plugin-dialog').close();
  $('plugin-copy').onclick = () => void copyCommand();
  $('plugin-approve').onclick = () => void moderatePlugin('approve'); $('plugin-reject').onclick = () => void moderatePlugin('reject');
  $('plugin-refresh').onclick = $('plugin-retry').onclick = () => void loadPlugins();
  document.querySelectorAll('[data-plugin-status]').forEach((button) => button.onclick = () => { state.pluginStatus = button.dataset.pluginStatus; document.querySelectorAll('[data-plugin-status]').forEach((node) => node.setAttribute('aria-pressed', String(node === button))); void loadPlugins(); });
  window.addEventListener('hashchange', () => setSection(sectionFromHash()));
  document.querySelectorAll('[data-preview]').forEach((button) => button.onclick = () => setPreview(button.dataset.preview));
  $('approve').onclick = () => void moderate('approve'); $('reject').onclick = () => void moderate('reject');
  document.querySelectorAll('[data-mode]').forEach((button) => button.onclick = () => { state.mode = button.dataset.mode; state.page = 1; document.querySelectorAll('[data-mode]').forEach((node) => node.setAttribute('aria-pressed', String(node === button))); void load(); });
  document.querySelectorAll('[data-status]').forEach((button) => button.onclick = () => { state.status = button.dataset.status; state.page = 1; document.querySelectorAll('[data-status]').forEach((node) => node.setAttribute('aria-pressed', String(node === button))); void load(); });
  $('search').oninput = () => { clearTimeout(searchTimer); searchTimer = setTimeout(() => { state.page = 1; void load(); }, 220); }; $('sort').onchange = () => { state.page = 1; void load(); };
  $('refresh').onclick = $('retry').onclick = () => void load(); $('previous').onclick = () => { if ($('previous').disabled) return; state.page = Math.max(1, state.page - 1); void load(); }; $('next').onclick = () => { if ($('next').disabled) return; state.page = Math.min(Math.max(1, Math.ceil(state.total / 24)), state.page + 1); void load(); };
  $('login-form').onsubmit = async (event) => { event.preventDefault(); const button = event.target.querySelector('button'); button.disabled = true; error('login-error', ''); try { await request('api/admin/session', { method: 'POST', headers: { 'Content-Type': 'application/json' }, body: JSON.stringify({ key: $('admin-key').value }) }); $('admin-key').value = ''; state.authenticated = true; renderAdmin(); } catch (exception) { error('login-error', exception.message); } finally { button.disabled = false; } };
  $('logout').onclick = async () => { try { await request('api/admin/logout', { method: 'POST' }); state.authenticated = false; renderAdmin(); } catch (exception) { toast(exception.message); } };
  if (adminPage) {
    applySection(sectionFromHash());
    ['upload-open', 'admin-link', 'catalogue'].forEach((id) => show(id, false)); show('public-link', true); show('review-filters', true); show('plugin-review-filters', true);
    request('api/admin/session').then((result) => { publicationMode(result.requires_approval); state.status = state.pluginStatus = state.requiresApproval ? 'pending' : 'approved'; document.querySelectorAll('[data-status]').forEach((node) => node.setAttribute('aria-pressed', String(node.dataset.status === state.status))); document.querySelectorAll('[data-plugin-status]').forEach((node) => node.setAttribute('aria-pressed', String(node.dataset.pluginStatus === state.pluginStatus))); state.authenticated = result.authenticated; renderAdmin(); if (!result.configured) error('login-error', '管理员入口尚未配置，请联系站点管理员。'); }).catch((exception) => { renderAdmin(); error('login-error', exception.message); });
  } else setSection(sectionFromHash());
})();
