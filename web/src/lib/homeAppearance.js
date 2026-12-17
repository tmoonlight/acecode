// 设置 > 外观 > 首页:背景、图标、标题。三样默认都跟随主题(标题 = 内置的
// 「我们该做什么？」两句,随界面语言翻译)。
//
// - 标题两段文字存在 daemon 的外观偏好里(web_ui.home_title_no_workspace /
//   home_title_workspace),空串 = 默认;`{workspace}` 换成项目名。
// - 背景、图标是两张图片文件(/api/config/home-appearance),有图 = 自定义,
//   删掉 = 跟随主题;版本号是内容哈希,前端按它判断要不要重新取图。

export const HOME_TITLE_MAX_LENGTH = 100;
export const HOME_TITLE_WORKSPACE_TOKEN = '{workspace}';
export const HOME_APPEARANCE_IMAGE_KINDS = Object.freeze(['background', 'icon']);
export const HOME_APPEARANCE_IMAGE_TYPES = Object.freeze(['image/png', 'image/jpeg', 'image/gif', 'image/webp']);
export const HOME_APPEARANCE_IMAGE_MAX_BYTES = Object.freeze({
  background: 16 * 1024 * 1024,
  icon: 4 * 1024 * 1024,
});
export const EMPTY_HOME_APPEARANCE_IMAGES = Object.freeze({ background: null, icon: null });

// 与 daemon 的 is_valid_web_ui_home_title 同口径:控制字符(含换行、制表)换成空格,
// 去掉首尾空白,最多 100 个字符(按码点数,一个汉字算一个)。不是字符串一律当空。
export function normalizeHomeTitleText(value) {
  if (typeof value !== 'string') return '';
  // eslint-disable-next-line no-control-regex
  const cleaned = value.replace(/[\u0000-\u001f\u007f]+/g, ' ').trim();
  return Array.from(cleaned).slice(0, HOME_TITLE_MAX_LENGTH).join('').trim();
}

// 用户自定义的首页标题;这一种情况没填时返回 null,由调用方显示内置文案。
// 自定义文字原样显示,不经过翻译(i18next 会解释里面的 {{…}})。
export function customHomeTitle({ noWorkspace, workspaceName = '', noWorkspaceTitle = '', workspaceTitle = '' } = {}) {
  if (noWorkspace) return normalizeHomeTitleText(noWorkspaceTitle) || null;
  const template = normalizeHomeTitleText(workspaceTitle);
  if (!template) return null;
  return template.split(HOME_TITLE_WORKSPACE_TOKEN).join(String(workspaceName || ''));
}

// 同组「图标」选了自己的图时的尺寸(CSS 像素)和裁切形状,与 daemon 的
// is_valid_web_ui_home_icon_size / is_valid_web_ui_home_icon_shape 同口径。
// fit = 整张图按比例放进方框、不裁切(以前的样子);rect / rounded / circle 把方框
// 铺满,多出来的部分按形状裁掉。主题自带的动态 Logo 不受这两项影响。
export const HOME_ICON_SIZE_DEFAULT = 48;
export const HOME_ICON_SIZE_MIN = 24;
export const HOME_ICON_SIZE_MAX = 160;
export const HOME_ICON_SHAPES = Object.freeze(['fit', 'rect', 'rounded', 'circle']);
export const HOME_ICON_SHAPE_DEFAULT = 'fit';

// 读配置用:不是范围内的整数(旧 daemon 没有这个键、手改坏了)一律按默认。
export function normalizeHomeIconSize(value) {
  return Number.isInteger(value) && value >= HOME_ICON_SIZE_MIN && value <= HOME_ICON_SIZE_MAX
    ? value
    : HOME_ICON_SIZE_DEFAULT;
}

// 设置页输入框里的文字:是数字就四舍五入并夹到范围内;不是数字返回 null(恢复原值)。
export function parseHomeIconSizeInput(text) {
  const trimmed = String(text ?? '').trim();
  if (!/^\d+(\.\d+)?$/.test(trimmed)) return null;
  return Math.min(HOME_ICON_SIZE_MAX, Math.max(HOME_ICON_SIZE_MIN, Math.round(Number(trimmed))));
}

export function normalizeHomeIconShape(value) {
  return HOME_ICON_SHAPES.includes(value) ? value : HOME_ICON_SHAPE_DEFAULT;
}

function normalizeImageEntry(value) {
  if (!value || typeof value !== 'object') return null;
  const version = typeof value.version === 'string' && /^[0-9a-f]{16}$/.test(value.version) ? value.version : '';
  const type = HOME_APPEARANCE_IMAGE_TYPES.includes(value.type) ? value.type : '';
  return version && type ? { version, type } : null;
}

// GET / PUT / DELETE /api/config/home-appearance 的返回;旧 daemon 没有这个接口时
// 调用方拿不到对象,一律当作两张都没有(跟随主题)。
export function normalizeHomeAppearanceImages(value) {
  return {
    background: normalizeImageEntry(value?.background),
    icon: normalizeImageEntry(value?.icon),
  };
}

export function homeAppearanceImageVersion(images, kind) {
  return images?.[kind]?.version || '';
}

// 选完文件、上传之前在前端先挡一遍,给出能看懂的原因;daemon 还会按文件头再验。
// 返回空串表示可以上传。
export function homeAppearanceImageProblem(file, kind) {
  if (!file) return '没有选择图片';
  if (!HOME_APPEARANCE_IMAGE_TYPES.includes(file.type)) return '只支持 PNG、JPEG、GIF、WebP 图片';
  const limit = HOME_APPEARANCE_IMAGE_MAX_BYTES[kind] || 0;
  if (!(file.size > 0) || file.size > limit) return `图片不能超过 ${Math.round(limit / 1024 / 1024)} MB`;
  return '';
}

export function homeAppearanceUploadErrorText(error) {
  const code = error?.body?.error || error?.code || '';
  if (code === 'IMAGE_TOO_LARGE') return '图片太大';
  if (code === 'UNSUPPORTED_IMAGE') return '只支持 PNG、JPEG、GIF、WebP 图片';
  return error?.message || '未知错误';
}

// 只有页面自己建的 blob: 地址才能进 CSS 的 url();其它一律不用(与主题壁纸同一规则)。
export function homeBackgroundCssValue(url) {
  if (typeof url !== 'string' || !url.startsWith('blob:') || /["()\s\\]/.test(url)) return null;
  return `url("${url}")`;
}

// 两张图的状态与对象 URL(App 一份,设置页和首页共用)。图按 blob 取回再转对象 URL,
// 与主题壁纸同一做法:远程访问要带令牌头,CSS 的 url() 带不上。
// 换图时先取到新图再换掉旧 URL,不会闪一下主题背景;取不到(文件被删)就当没有。
// deactivate 会释放全部 URL 并作废进行中的请求,activate 后可以重新 load。
export function createHomeAppearanceImageStore({
  api,
  createUrl = (blob) => URL.createObjectURL(blob),
  revoke = (url) => URL.revokeObjectURL(url),
} = {}) {
  const EMPTY_URLS = Object.freeze({ background: '', icon: '' });
  let snapshot = { images: EMPTY_HOME_APPEARANCE_IMAGES, urls: EMPTY_URLS };
  let loaded = { background: { version: '', url: '' }, icon: { version: '', url: '' } };
  let generation = 0;
  let active = false;
  let requestTicket = 0;
  let appliedTicket = 0;
  const fetchTicket = { background: 0, icon: 0 };
  const listeners = new Set();

  const emit = (patch) => {
    snapshot = { ...snapshot, ...patch };
    for (const listener of listeners) listener();
  };
  const drop = (kind) => {
    const previous = loaded[kind].url;
    loaded = { ...loaded, [kind]: { version: '', url: '' } };
    if (snapshot.urls[kind]) emit({ urls: { ...snapshot.urls, [kind]: '' } });
    if (previous) revoke(previous);
  };
  const sync = async (kind, version, gen) => {
    const ticket = ++fetchTicket[kind];
    if (!version) { drop(kind); return; }
    if (loaded[kind].version === version && loaded[kind].url) return;
    try {
      const blob = await api.readHomeAppearanceImage(kind, version);
      if (gen !== generation || ticket !== fetchTicket[kind]) return;
      const url = createUrl(blob);
      const previous = loaded[kind].url;
      loaded = { ...loaded, [kind]: { version, url } };
      emit({ urls: { ...snapshot.urls, [kind]: url } });
      if (previous) revoke(previous);
    } catch {
      if (gen === generation && ticket === fetchTicket[kind]) drop(kind);
    }
  };
  // 晚到的旧响应不能盖掉新响应(例如启动时的读取慢于刚完成的上传)。
  const applyState = (value, ticket, gen) => {
    if (gen !== generation || ticket < appliedTicket) return Promise.resolve();
    appliedTicket = ticket;
    const images = normalizeHomeAppearanceImages(value);
    emit({ images });
    return Promise.all(HOME_APPEARANCE_IMAGE_KINDS.map((kind) => sync(kind, images[kind]?.version || '', gen)));
  };
  const run = async (request) => {
    const ticket = ++requestTicket;
    const gen = generation;
    const value = await request();
    await applyState(value, ticket, gen);
    return snapshot.images;
  };

  return {
    subscribe(listener) {
      listeners.add(listener);
      return () => listeners.delete(listener);
    },
    getSnapshot() {
      return snapshot;
    },
    activate() {
      if (active) return;
      active = true;
      generation += 1;
    },
    deactivate() {
      if (!active) return;
      active = false;
      generation += 1;
      for (const kind of HOME_APPEARANCE_IMAGE_KINDS) {
        if (loaded[kind].url) revoke(loaded[kind].url);
      }
      loaded = { background: { version: '', url: '' }, icon: { version: '', url: '' } };
      snapshot = { images: EMPTY_HOME_APPEARANCE_IMAGES, urls: EMPTY_URLS };
      for (const listener of listeners) listener();
    },
    // 旧 daemon 没有这个接口:当作两张都没有,不报错。
    load() {
      return run(() => api.getHomeAppearance()).catch(() => snapshot.images);
    },
    upload(kind, file) {
      return run(() => api.uploadHomeAppearanceImage(kind, file));
    },
    remove(kind) {
      return run(() => api.deleteHomeAppearanceImage(kind));
    },
  };
}
