import {
  DEFAULT_COLOR_THEME,
  isAiColorTheme,
  isValidColorTheme,
} from './colorTheme.js';
import {
  DEFAULT_FONT_SIZE,
  FONT_SIZE_VALUES,
} from './uiPrefs.js';
import { DEFAULT_BUSY_SEND_MODE, normalizeBusySendMode } from './inputBarState.js';
import { DEFAULT_CODE_THEME, normalizeCodeTheme } from './codeTheme.js';
import { DEFAULT_SIDE_CHAT_RETENTION, normalizeSideChatRetention } from './sideChatRetention.js';
import { DEFAULT_WEATHER_PLACEMENT, normalizeWeatherPlacement } from './weatherPlacement.js';
import {
  HOME_ICON_SHAPE_DEFAULT,
  HOME_ICON_SIZE_DEFAULT,
  normalizeHomeIconShape,
  normalizeHomeIconSize,
  normalizeHomeTitleText,
} from './homeAppearance.js';

export const APPEARANCE_THEME_VALUES = Object.freeze(['system', 'light', 'dark']);
// 设置 > 外观 > 子代理头像:花瓣(geometric,默认)/ 像素小人(pixel)。
export const SUBAGENT_AVATAR_STYLE_VALUES = Object.freeze(['geometric', 'pixel']);
export const DEFAULT_APPEARANCE_PREFERENCES = Object.freeze({
  theme: 'system',
  colorTheme: DEFAULT_COLOR_THEME,
  fontSize: DEFAULT_FONT_SIZE,
  sidebarSessionTime: true,
  messageAutoCollapse: true,
  themeVariant: '',
  themeEffects: true,
  // 天气效果显示在哪里:默认只在新建任务首页(lib/weatherPlacement.js)。
  weatherPlacement: DEFAULT_WEATHER_PLACEMENT,
  themeSounds: true,
  subagentAvatarStyle: 'geometric',
  // 设置 > 常规 > 输入框:显示预测消息 / 后续消息处理方式。与外观一起存在 daemon 的 web_ui 里,
  // 桌面版启动注入不带这两项,启动后由 GET 补上。
  followUpPrompts: true,
  // 同组:首页任务建议是否由模型按最近会话生成;关掉时首页只显示固定卡片,不调模型。
  homeIntentPrompts: true,
  // 同组「新会话沿用上次选择的模型」:关掉时新会话用默认模型。上次选的是哪个由 daemon 记在 state.json。
  newSessionLastModel: true,
  busySendMode: DEFAULT_BUSY_SEND_MODE,
  // 同组:编辑消息前确认。确认框里勾「不再显示」会关掉它。
  confirmMessageEdit: true,
  // 设置 > 常规 > 对话「任务结束时询问下一步」:回合末尾带问题和按钮的框(lib/nextStepBox.js)。
  nextStepBox: true,
  // 同组「展示思考过程」:每个回合的思考汇成一个可折叠区域(lib/transcriptProjection.js)。默认关。
  showThinking: false,
  // 设置 > 常规 > 侧边聊天保留时间:30m / 1d / forever,同样启动后由 GET 补上。
  sideChatRetention: DEFAULT_SIDE_CHAT_RETENTION,
  // 代码块 / 文件预览的明暗:auto 跟随界面,light / dark 是手动切换的结果(lib/codeTheme.js)。
  codeTheme: DEFAULT_CODE_THEME,
  // 设置 > 外观 > 首页「标题」:空串 = 内置文案(lib/homeAppearance.js)。
  homeTitleNoWorkspace: '',
  homeTitleWorkspace: '',
  // 同组「图标」选了「无」:首页标题上方不画图标。默认关。
  homeIconHidden: false,
  // 同组:自定义图标的尺寸(px)和裁切形状(fit / rect / rounded / circle)。
  homeIconSize: HOME_ICON_SIZE_DEFAULT,
  homeIconShape: HOME_ICON_SHAPE_DEFAULT,
});

const FONT_SIZE_SET = new Set(FONT_SIZE_VALUES);

export function systemThemeFallback(scope = globalThis) {
  const matchMedia = scope?.matchMedia || scope?.window?.matchMedia;
  try {
    return typeof matchMedia === 'function'
      && matchMedia.call(scope?.window || scope, '(prefers-color-scheme: dark)').matches
      ? 'dark'
      : 'light';
  } catch {
    return 'light';
  }
}

function inputColorTheme(value) {
  return value?.color_theme ?? value?.colorTheme;
}

function inputFontSize(value) {
  return value?.font_size ?? value?.fontSize;
}

// 布尔字段刻意宽松:只有显式 false 才关。旧 daemon 不返回这个键时按默认(开)
// 处理,不能让它把整份外观偏好判成「不支持」——那会连主题一起回退。
function inputSidebarSessionTime(value) {
  return (value?.sidebar_session_time ?? value?.sidebarSessionTime) !== false;
}

function inputMessageAutoCollapse(value) {
  return (value?.message_auto_collapse ?? value?.messageAutoCollapse) !== false;
}

// Variant IDs come from the selected theme package; an empty string means its
// first (default) variant. Unknown IDs are kept and resolved by the renderer.
export function validThemeVariantId(value) {
  return value === '' || (typeof value === 'string' && value.length <= 24
    && /^[a-z0-9]+(?:-[a-z0-9]+)*$/.test(value));
}

function inputThemeVariant(value) {
  const variant = value?.theme_variant ?? value?.themeVariant;
  return validThemeVariantId(variant) ? variant : '';
}

// Theme motion defaults on; only an explicit false turns it off. Older daemons
// that do not return the key keep the default instead of failing the parse.
function inputThemeEffects(value) {
  return (value?.theme_effects ?? value?.themeEffects) !== false;
}

function inputWeatherPlacement(value) {
  return normalizeWeatherPlacement(value?.weather_placement ?? value?.weatherPlacement);
}

// Sound effects of themes that declare them; same default-on rule.
function inputThemeSounds(value) {
  return (value?.theme_sounds ?? value?.themeSounds) !== false;
}

// 不认识的值和旧 daemon 不返回这个键时都按默认(花瓣),不让它拖垮整份外观偏好。
function inputSubagentAvatarStyle(value) {
  const style = value?.subagent_avatar_style ?? value?.subagentAvatarStyle;
  return SUBAGENT_AVATAR_STYLE_VALUES.includes(style)
    ? style
    : DEFAULT_APPEARANCE_PREFERENCES.subagentAvatarStyle;
}

function inputFollowUpPrompts(value) {
  return (value?.follow_up_prompts ?? value?.followUpPrompts) !== false;
}

function inputHomeIntentPrompts(value) {
  return (value?.home_intent_prompts ?? value?.homeIntentPrompts) !== false;
}

function inputNewSessionLastModel(value) {
  return (value?.new_session_last_model ?? value?.newSessionLastModel) !== false;
}

function inputBusySendMode(value) {
  return normalizeBusySendMode(value?.busy_send_mode ?? value?.busySendMode);
}

function inputConfirmMessageEdit(value) {
  return (value?.confirm_message_edit ?? value?.confirmMessageEdit) !== false;
}

function inputNextStepBox(value) {
  return (value?.next_step_box ?? value?.nextStepBox) !== false;
}

// 默认关:只有显式 true 才开。旧 daemon 不返回这个键时保持关,不能照上面的 !== false 写。
function inputShowThinking(value) {
  return (value?.show_thinking ?? value?.showThinking) === true;
}

function inputSideChatRetention(value) {
  return normalizeSideChatRetention(value?.side_chat_retention ?? value?.sideChatRetention);
}

// 旧 daemon 不返回这个键、或值不认识时按 auto,不拖垮整份外观偏好。
function inputCodeTheme(value) {
  return normalizeCodeTheme(value?.code_theme ?? value?.codeTheme);
}

// 换了主题(明暗设置、配色主题、主题变体任一项)而这次没有指定代码明暗时,
// 之前手动切换的代码明暗作废,回到跟随主题。
// 旧 daemon 不返回这两个键时按空串(默认文案);不合规的文字按规则清理,不拖垮整份外观偏好。
function inputHomeTitleNoWorkspace(value) {
  return normalizeHomeTitleText(value?.home_title_no_workspace ?? value?.homeTitleNoWorkspace);
}

function inputHomeTitleWorkspace(value) {
  return normalizeHomeTitleText(value?.home_title_workspace ?? value?.homeTitleWorkspace);
}

// 默认关:只有显式 true 才隐藏,旧 daemon 不返回这个键时照常显示图标。
function inputHomeIconHidden(value) {
  return (value?.home_icon_hidden ?? value?.homeIconHidden) === true;
}

// 旧 daemon 不返回这两个键、或值不合规时按默认(48px、不裁切)。
function inputHomeIconSize(value) {
  return normalizeHomeIconSize(value?.home_icon_size ?? value?.homeIconSize);
}

function inputHomeIconShape(value) {
  return normalizeHomeIconShape(value?.home_icon_shape ?? value?.homeIconShape);
}

function codeThemeAfterPatch(current, patch) {
  const explicit = patch?.codeTheme ?? patch?.code_theme;
  if (explicit !== undefined) return explicit;
  const changed = (next, previous) => next !== undefined && next !== previous;
  const themeChanged = changed(patch?.theme, current?.theme)
    || changed(patch?.colorTheme ?? patch?.color_theme, current?.colorTheme)
    || changed(patch?.themeVariant ?? patch?.theme_variant, current?.themeVariant);
  return themeChanged ? DEFAULT_CODE_THEME : current?.codeTheme;
}

export function effectiveAppearanceTheme(value, scope = globalThis) {
  return value === 'light' || value === 'dark'
    ? value
    : systemThemeFallback(scope);
}

export function normalizeAppearancePreferences(value, scope = globalThis) {
  const themePreference = APPEARANCE_THEME_VALUES.includes(value?.theme)
    ? value.theme
    : DEFAULT_APPEARANCE_PREFERENCES.theme;
  const colorTheme = inputColorTheme(value);
  const fontSize = inputFontSize(value);
  return {
    theme: themePreference,
    colorTheme: isValidColorTheme(colorTheme)
      ? colorTheme
      : DEFAULT_APPEARANCE_PREFERENCES.colorTheme,
    fontSize: FONT_SIZE_SET.has(fontSize)
      ? fontSize
      : DEFAULT_APPEARANCE_PREFERENCES.fontSize,
    sidebarSessionTime: inputSidebarSessionTime(value),
    messageAutoCollapse: inputMessageAutoCollapse(value),
    themeVariant: inputThemeVariant(value),
    themeEffects: inputThemeEffects(value),
    weatherPlacement: inputWeatherPlacement(value),
    themeSounds: inputThemeSounds(value),
    subagentAvatarStyle: inputSubagentAvatarStyle(value),
    followUpPrompts: inputFollowUpPrompts(value),
    homeIntentPrompts: inputHomeIntentPrompts(value),
    newSessionLastModel: inputNewSessionLastModel(value),
    busySendMode: inputBusySendMode(value),
    confirmMessageEdit: inputConfirmMessageEdit(value),
    nextStepBox: inputNextStepBox(value),
    showThinking: inputShowThinking(value),
    sideChatRetention: inputSideChatRetention(value),
    codeTheme: inputCodeTheme(value),
    homeTitleNoWorkspace: inputHomeTitleNoWorkspace(value),
    homeTitleWorkspace: inputHomeTitleWorkspace(value),
    homeIconHidden: inputHomeIconHidden(value),
    homeIconSize: inputHomeIconSize(value),
    homeIconShape: inputHomeIconShape(value),
  };
}

export function parseAppearancePreferences(value, scope = globalThis) {
  if (!value || typeof value !== 'object') return null;
  const colorTheme = inputColorTheme(value);
  const fontSize = inputFontSize(value);
  if (!APPEARANCE_THEME_VALUES.includes(value.theme)
      || !isValidColorTheme(colorTheme)
      || !FONT_SIZE_SET.has(fontSize)) {
    return null;
  }
  return {
    theme: value.theme,
    colorTheme,
    fontSize,
    sidebarSessionTime: inputSidebarSessionTime(value),
    messageAutoCollapse: inputMessageAutoCollapse(value),
    themeVariant: inputThemeVariant(value),
    themeEffects: inputThemeEffects(value),
    weatherPlacement: inputWeatherPlacement(value),
    themeSounds: inputThemeSounds(value),
    subagentAvatarStyle: inputSubagentAvatarStyle(value),
    followUpPrompts: inputFollowUpPrompts(value),
    homeIntentPrompts: inputHomeIntentPrompts(value),
    newSessionLastModel: inputNewSessionLastModel(value),
    busySendMode: inputBusySendMode(value),
    confirmMessageEdit: inputConfirmMessageEdit(value),
    nextStepBox: inputNextStepBox(value),
    showThinking: inputShowThinking(value),
    sideChatRetention: inputSideChatRetention(value),
    codeTheme: inputCodeTheme(value),
    homeTitleNoWorkspace: inputHomeTitleNoWorkspace(value),
    homeTitleWorkspace: inputHomeTitleWorkspace(value),
    homeIconHidden: inputHomeIconHidden(value),
    homeIconSize: inputHomeIconSize(value),
    homeIconShape: inputHomeIconShape(value),
  };
}

export function appearanceBootstrapPreferences(scope = globalThis) {
  return parseAppearancePreferences(scope?.__ACECODE_APPEARANCE__, scope);
}

export function initialAppearancePreferences(scope = globalThis) {
  return appearanceBootstrapPreferences(scope)
    || normalizeAppearancePreferences(DEFAULT_APPEARANCE_PREFERENCES, scope);
}

export function mergeAppearancePreferences(current, patch, scope = globalThis) {
  return normalizeAppearancePreferences({
    theme: patch?.theme ?? current?.theme,
    colorTheme: patch?.colorTheme ?? patch?.color_theme ?? current?.colorTheme,
    fontSize: patch?.fontSize ?? patch?.font_size ?? current?.fontSize,
    sidebarSessionTime: patch?.sidebarSessionTime
      ?? patch?.sidebar_session_time
      ?? current?.sidebarSessionTime,
    messageAutoCollapse: patch?.messageAutoCollapse
      ?? patch?.message_auto_collapse
      ?? current?.messageAutoCollapse,
    themeVariant: patch?.themeVariant
      ?? patch?.theme_variant
      ?? current?.themeVariant,
    themeEffects: patch?.themeEffects
      ?? patch?.theme_effects
      ?? current?.themeEffects,
    weatherPlacement: patch?.weatherPlacement
      ?? patch?.weather_placement
      ?? current?.weatherPlacement,
    themeSounds: patch?.themeSounds
      ?? patch?.theme_sounds
      ?? current?.themeSounds,
    subagentAvatarStyle: patch?.subagentAvatarStyle
      ?? patch?.subagent_avatar_style
      ?? current?.subagentAvatarStyle,
    followUpPrompts: patch?.followUpPrompts
      ?? patch?.follow_up_prompts
      ?? current?.followUpPrompts,
    homeIntentPrompts: patch?.homeIntentPrompts
      ?? patch?.home_intent_prompts
      ?? current?.homeIntentPrompts,
    newSessionLastModel: patch?.newSessionLastModel
      ?? patch?.new_session_last_model
      ?? current?.newSessionLastModel,
    busySendMode: patch?.busySendMode
      ?? patch?.busy_send_mode
      ?? current?.busySendMode,
    confirmMessageEdit: patch?.confirmMessageEdit
      ?? patch?.confirm_message_edit
      ?? current?.confirmMessageEdit,
    nextStepBox: patch?.nextStepBox
      ?? patch?.next_step_box
      ?? current?.nextStepBox,
    showThinking: patch?.showThinking
      ?? patch?.show_thinking
      ?? current?.showThinking,
    sideChatRetention: patch?.sideChatRetention
      ?? patch?.side_chat_retention
      ?? current?.sideChatRetention,
    codeTheme: codeThemeAfterPatch(current, patch),
    homeTitleNoWorkspace: patch?.homeTitleNoWorkspace
      ?? patch?.home_title_no_workspace
      ?? current?.homeTitleNoWorkspace,
    homeTitleWorkspace: patch?.homeTitleWorkspace
      ?? patch?.home_title_workspace
      ?? current?.homeTitleWorkspace,
    homeIconHidden: patch?.homeIconHidden
      ?? patch?.home_icon_hidden
      ?? current?.homeIconHidden,
    homeIconSize: patch?.homeIconSize
      ?? patch?.home_icon_size
      ?? current?.homeIconSize,
    homeIconShape: patch?.homeIconShape
      ?? patch?.home_icon_shape
      ?? current?.homeIconShape,
  }, scope);
}

export function appearancePreferencesToApi(value, scope = globalThis) {
  const normalized = normalizeAppearancePreferences(value, scope);
  return {
    show_acecode_avatar: false,
    theme: normalized.theme,
    color_theme: normalized.colorTheme,
    font_size: normalized.fontSize,
    sidebar_session_time: normalized.sidebarSessionTime,
    message_auto_collapse: normalized.messageAutoCollapse,
    theme_variant: normalized.themeVariant,
    theme_effects: normalized.themeEffects,
    weather_placement: normalized.weatherPlacement,
    theme_sounds: normalized.themeSounds,
    subagent_avatar_style: normalized.subagentAvatarStyle,
    follow_up_prompts: normalized.followUpPrompts,
    home_intent_prompts: normalized.homeIntentPrompts,
    new_session_last_model: normalized.newSessionLastModel,
    busy_send_mode: normalized.busySendMode,
    confirm_message_edit: normalized.confirmMessageEdit,
    next_step_box: normalized.nextStepBox,
    show_thinking: normalized.showThinking,
    side_chat_retention: normalized.sideChatRetention,
    code_theme: normalized.codeTheme,
    home_title_no_workspace: normalized.homeTitleNoWorkspace,
    home_title_workspace: normalized.homeTitleWorkspace,
    home_icon_hidden: normalized.homeIconHidden,
    home_icon_size: normalized.homeIconSize,
    home_icon_shape: normalized.homeIconShape,
  };
}

export function createAppearancePersistenceController({
  initial,
  apply,
  save,
  onError = () => {},
  scope = globalThis,
}) {
  let visible = normalizeAppearancePreferences(initial, scope);
  let confirmed = visible;
  let revision = 0;
  let queue = Promise.resolve();
  let active = true;
  const deletedColorThemes = new Set();
  const withoutDeletedTheme = (value) => deletedColorThemes.has(value.colorTheme)
    ? { ...value, colorTheme: DEFAULT_COLOR_THEME } : value;

  const applyIfActive = (value) => {
    if (active) apply?.(value);
  };

  return {
    restore(value) {
      const parsed = parseAppearancePreferences(value, scope);
      if (!parsed || revision !== 0 || deletedColorThemes.size > 0) return false;
      visible = parsed;
      confirmed = parsed;
      applyIfActive(parsed);
      return true;
    },

    change(patch, { silent = false, expectedAppearance } = {}) {
      const target = withoutDeletedTheme(mergeAppearancePreferences(visible, patch, scope));
      visible = target;
      revision += 1;
      const changeRevision = revision;
      applyIfActive(target);

      queue = queue
        .then(async () => {
          const payload = appearancePreferencesToApi(withoutDeletedTheme(target), scope);
          if (expectedAppearance) payload.expected_appearance = expectedAppearance;
          const response = await save(payload);
          const persisted = parseAppearancePreferences(response, scope);
          if (!persisted) {
            throw new Error('当前 daemon 不支持外观配置持久化');
          }
          confirmed = withoutDeletedTheme(persisted);
          if (changeRevision === revision) {
            visible = confirmed;
            applyIfActive(confirmed);
          }
        })
        .catch((error) => {
          if (changeRevision !== revision) return;
          visible = confirmed;
          applyIfActive(confirmed);
          if (active && !silent) onError(error);
        });
      return queue;
    },

    removeColorTheme(id, remove) {
      if (!isAiColorTheme(id)) return Promise.reject(new Error('内置主题不能导出或删除'));
      // Put removal between complete appearance snapshots. Later font/theme
      // changes may already be visible, so only replace references to this ID.
      const removal = queue.then(async () => {
        const result = await remove();
        if (result?.deleted !== true || result.id !== id) throw new Error('删除主题返回了无效结果，请刷新后重试');
        deletedColorThemes.add(id);
        confirmed = withoutDeletedTheme(parseAppearancePreferences(result.ui_preferences, scope) || confirmed);
        const next = withoutDeletedTheme(visible);
        if (next !== visible) {
          visible = next;
          applyIfActive(visible);
        }
        return result;
      });
      // The caller owns deletion feedback; a failed deletion cannot poison the
      // appearance queue or roll back unrelated, later user preferences.
      queue = removal.catch(() => {});
      return removal;
    },

    current() {
      return visible;
    },

    confirmed() {
      return confirmed;
    },

    idle() {
      return queue;
    },

    dispose() {
      active = false;
    },
  };
}
