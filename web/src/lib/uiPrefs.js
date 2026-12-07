export const UI_PREFS_STORAGE_KEY = 'acecode.uiPrefs.v1';
export const DEFAULT_FONT_SIZE = 'medium';
export const FONT_SIZE_VALUES = ['small', 'medium', 'large'];

export const DEFAULT_UI_PREFS = {
  view: 'single',
  // 整个右侧工作区(列表 + 详情)的总折叠开关。首屏默认收起。
  sidePanelCollapsed: true,
  // 最右侧导航列表的独立折叠开关。缺省为 false,兼容旧版 v1 偏好。
  sidePanelListCollapsed: false,
  sidebarCollapsed: false,
  // 摘要面板默认收起，停靠与悬浮共用这个开关。
  summaryPanelCollapsed: true,
  // 右侧面板"最大化":用整个聊天主区显示 SidePanel,聊天列表/输入框被
  // 隐藏,只剩左侧 sidebar(若 sidebar 也折叠就是全屏 SidePanel)。再点一
  // 次回到默认布局。跨刷新持久化,符合"用户操作过最大化就保留状态"。
  sidePanelMaximized: false,
  showAceCodeAvatar: false,
  fontSize: DEFAULT_FONT_SIZE,
  // 侧栏会话行是否显示相对时间。产品默认开;关掉之后时间只在行的
  // hover 卡片里出现,不会彻底消失。
  sidebarSessionTime: true,
  messageAutoCollapse: true,
};

const ALLOWED_VIEWS = new Set(['single', 'grid4', 'grid9']);
const ALLOWED_FONT_SIZES = new Set(FONT_SIZE_VALUES);

export function validateUiPrefs(v) {
  return v && typeof v === 'object'
    && ALLOWED_VIEWS.has(v.view)
    && typeof v.sidePanelCollapsed === 'boolean'
    && (v.sidePanelListCollapsed == null || typeof v.sidePanelListCollapsed === 'boolean')
    && (v.sidebarCollapsed == null || typeof v.sidebarCollapsed === 'boolean')
    && (v.summaryPanelCollapsed == null || typeof v.summaryPanelCollapsed === 'boolean')
    && (v.sidePanelMaximized == null || typeof v.sidePanelMaximized === 'boolean')
    && (v.showAceCodeAvatar == null || typeof v.showAceCodeAvatar === 'boolean')
    && (v.fontSize == null || ALLOWED_FONT_SIZES.has(v.fontSize))
    && (v.sidebarSessionTime == null || typeof v.sidebarSessionTime === 'boolean')
    && (v.messageAutoCollapse == null || typeof v.messageAutoCollapse === 'boolean');
}

export function effectiveShowAceCodeAvatar(uiPrefs) {
  return false;
}

export function effectiveSidePanelListCollapsed(uiPrefs) {
  return uiPrefs?.sidePanelListCollapsed === true;
}

export function summaryPanelHidden(uiPrefs) {
  return uiPrefs?.summaryPanelCollapsed ?? DEFAULT_UI_PREFS.summaryPanelCollapsed;
}

// 右侧面板只有详情页签这一块(列表在页签里面):总开关收着,或者没有页签可显示,就是看不见。
export function rightPanelHidden(uiPrefs, previewPanelVisible = false) {
  return uiPrefs?.sidePanelCollapsed === true || !previewPanelVisible;
}

// sidePanelListCollapsed 是页签里那一栏列表(文件树 / 变更列表)的收起偏好,开合右侧面板不动它。
export function toggleRightPanel(uiPrefs, previewPanelVisible = false) {
  return rightPanelHidden(uiPrefs, previewPanelVisible)
    ? expandRightPanel(uiPrefs)
    : { ...uiPrefs, sidePanelCollapsed: true };
}

// 把收着的右侧面板重新打开:只展开总开关。调用方要保证展开后有页签可看。
export function expandRightPanel(uiPrefs) {
  return uiPrefs?.sidePanelCollapsed === true ? { ...uiPrefs, sidePanelCollapsed: false } : uiPrefs;
}

// 打开详情:与展开相同,列表的收起偏好原样保留。
export function revealRightPanelDetails(uiPrefs) {
  return expandRightPanel(uiPrefs);
}

export function effectiveFontSize(uiPrefs) {
  return ALLOWED_FONT_SIZES.has(uiPrefs?.fontSize)
    ? uiPrefs.fontSize
    : DEFAULT_FONT_SIZE;
}

export function effectiveSidebarSessionTime(uiPrefs) {
  return uiPrefs?.sidebarSessionTime !== false;
}

export function effectiveMessageAutoCollapse(uiPrefs) {
  return uiPrefs?.messageAutoCollapse !== false;
}
