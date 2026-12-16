import assert from 'node:assert/strict';
import fs from 'node:fs';
import path from 'node:path';
import { fileURLToPath } from 'node:url';

const srcRoot = path.resolve(path.dirname(fileURLToPath(import.meta.url)), '..');

function source(relativePath) {
  return fs.readFileSync(path.join(srcRoot, relativePath), 'utf8');
}

function run(name, fn) {
  try {
    fn();
    console.log(`[pass] ${name}`);
  } catch (error) {
    console.error(`[fail] ${name}`);
    throw error;
  }
}

function expectInOrder(text, markers) {
  let cursor = -1;
  for (const marker of markers) {
    const index = text.indexOf(marker, cursor + 1);
    assert.notEqual(index, -1, `missing marker: ${marker}`);
    assert.ok(index > cursor, `marker is out of order: ${marker}`);
    cursor = index;
  }
}

run('global, workspace, and active-session composers share integrated session controls', () => {
  const chatView = source('components/ChatView.jsx');
  const inputBar = source('components/InputBar.jsx');
  const sessionControlProps = chatView.match(/sessionControls=\{\{/g) || [];
  const gitPills = chatView.match(/<GitSessionPill/g) || [];

  assert.equal(sessionControlProps.length, 2);
  assert.equal(gitPills.length, 2);
  assert.match(chatView, /const homeTokenBudget = useMemo\(\(\) => normalizeTokenBudget\(\{/);
  assert.match(chatView, /tokenBudget: homeTokenBudget/);
  assert.match(chatView, /tokenBudget,\s+permissionMode,/);
  assert.match(inputBar, /textareaBaseHeight = LINE_HEIGHT \* 2 \+ textareaVerticalPadding/);
  assert.doesNotMatch(chatView, /import \{ StatusBar \}/);
  assert.doesNotMatch(chatView, /<StatusBar/);
});

run('new-conversation hero composer alone uses the 700 by 120 layout', () => {
  const chatView = source('components/ChatView.jsx');
  const inputBar = source('components/InputBar.jsx');
  const styles = source('styles/globals.css');

  assert.match(
    chatView,
    /data-tour-target="home-composer" className="ace-home-composer"/,
  );
  assert.match(
    styles,
    /\.ace-home-content\s*\{[^}]*width: min\(100%, 660px\);/s,
  );
  assert.match(
    styles,
    /\.ace-home-panel\s*\{[^}]*display: grid;[^}]*grid-template-rows: minmax\(95px, 1fr\) auto minmax\(0, 1fr\);[^}]*padding: 0 28px;/s,
  );
  assert.match(
    styles,
    /\.ace-home-content\s*\{[^}]*grid-row: 2;[^}]*justify-self: center;/s,
  );
  assert.match(
    styles,
    /\.ace-home-composer\s*\{[^}]*width: 700px;[^}]*max-width: calc\(100% \+ 40px\);/s,
  );
  assert.match(
    styles,
    /\.ace-inputbar-hero-card\s*\{[^}]*min-height: 120px;[^}]*display: flex;[^}]*flex-direction: column;/s,
  );
  assert.match(
    inputBar,
    /isHero \? 'ace-inputbar-hero-card rounded-2xl' : 'rounded-xl'/,
  );
  assert.match(
    inputBar,
    /isHero && 'ace-inputbar-hero-editor'/,
  );
});

run('composer footer preserves required left-to-right control order', () => {
  const component = source('components/ComposerSessionControls.jsx');
  const footer = component.slice(component.indexOf('data-composer-session-controls="true"'));

  expectInOrder(footer, [
    'data-composer-control="add-context"',
    'data-composer-control="goal"',
    'data-composer-control="swarm-mode"',
    'data-composer-control="expert"',
    'data-composer-control="expert-pending"',
    'data-composer-control="permission"',
    'data-composer-control="selected-contexts"',
    '<ModelLoadIndicator load={modelLoad} />',
    'data-composer-control="token-budget"',
    'data-composer-control="model"',
    'data-composer-control="submit"',
  ]);
  assert.match(footer, /\{expertName && \(/);
  // 蜂群模式分星型 / 网状两种(add-mesh-swarm-mode),芯片文案按模式给出。
  assert.match(footer, /\{swarmTag && \(/);
  assert.match(footer, /data-composer-control="swarm-mode"[\s\S]*status=\{swarmTag\.status\}/);
  assert.match(component, /status: '已开启蜂群模式（网状）'/);
  assert.match(component, /status: '已开启蜂群模式（星型）'/);
  assert.match(footer, /<SwarmModeIcon size=\{16\}/);
  assert.match(footer, /aria-label="关闭蜂群模式"/);
  assert.match(footer, /data-composer-control="expert"[\s\S]*status=\{`已派遣/);
  assert.match(footer, /当前专家组件：\$\{expertName\}/);
  assert.doesNotMatch(footer, /openMenu === 'expert'|onExpertChange|expertLocked/);
});

run('swarm and expert selections survive submission until explicitly changed', () => {
  const chatView = source('components/ChatView.jsx');
  const inputBar = source('components/InputBar.jsx');
  const icon = source('components/SwarmModeIcon.jsx');

  assert.match(inputBar, /role="menuitemcheckbox"/);
  // 两个互斥的菜单项:蜂群模式（星型）/（网状）。
  assert.match(inputBar, /\['star', 'mesh'\]\.map\(\(mode\) =>/);
  assert.match(inputBar, /role="menuitemradio"/);
  assert.match(inputBar, /aria-checked=\{activeSwarmMode === mode\}/);
  assert.match(inputBar, /<SwarmModeIcon size=\{15\}/);
  assert.match(inputBar, /\{swarmModeLabel\(mode\)\}/);
  assert.match(icon, /<VsIcon name="Swarm" size=\{size\} className=\{className\}/);
  assert.doesNotMatch(icon, /<svg|<polygon|strokeWidth/);

  // 会话级模式:芯片 = 服务端值 + 未提交的本地选择,只有不同才随消息提交。
  assert.match(chatView, /const \[composerSwarmChoice, setComposerSwarmChoice\] = useState\(null\)/);
  assert.match(chatView, /effectiveSwarmMode\(composerSwarmChoice, transcriptSwarmMode\)/);
  assert.match(chatView, /swarmModeForSubmission\(composerSwarmChoice, transcriptSwarmMode\)/);
  assert.match(source('lib/composerSubmission.js'), /if \(swarmMode\) payload\.swarm_mode = swarmMode/);
  assert.match(chatView, /swarmMode: composerSwarmMode/);
  assert.match(chatView, /const explicitHomeSend = !isBuiltin && \(hasExtras \|\| hasSwarmMode/);
  assert.match(chatView, /preserveExtras: hasExtras \|\| hasSwarmMode/);
  assert.match(
    chatView,
    /const expertOptions = homeExpertId \? \{ expert_id: homeExpertId, expertId: homeExpertId \} : \{\}/,
  );
  assert.match(chatView, /if \(sid\) \{[\s\S]{0,80}setSessionExpertId\(expertId\)/);
  assert.match(inputBar, /onDisableSwarm=\{\(\) => onSwarmModeChange\?\.\('off'\)\}/);

  const cleanupStart = chatView.indexOf('const clearComposerExtras = useCallback');
  const resetStart = chatView.indexOf('const resetComposerContextSelections = useCallback');
  const createStart = chatView.indexOf('const createHomeComposerSession = useStableCallback');
  assert.ok(cleanupStart >= 0 && resetStart > cleanupStart && createStart > resetStart);
  const submissionCleanup = chatView.slice(cleanupStart, resetStart);
  assert.doesNotMatch(
    submissionCleanup,
    /setComposerSwarmChoice|setHomeExpertId|setSessionExpertId|onSessionExpertChanged/,
  );
  const contextReset = chatView.slice(resetStart, createStart);
  assert.match(contextReset, /clearComposerExtras\(\)/);
  assert.match(contextReset, /setComposerSwarmChoice\(null\)/);
  assert.match(chatView, /resetComposerContextSelections\(\)/);
  assert.doesNotMatch(chatView, /clearComposerExtras\(\{[^)]*preserveSwarm/);

  const submitStart = chatView.indexOf('const submit = useStableCallback');
  const drainStart = chatView.indexOf('const drainQueuedInput = useStableCallback');
  assert.ok(submitStart >= 0 && drainStart > submitStart);
  assert.doesNotMatch(
    chatView.slice(submitStart, drainStart),
    /resetComposerContextSelections|setHomeExpertId|setSessionExpertId/,
  );
});

run('selected contexts remain accessible while the composer footer stays on one row', () => {
  const component = source('components/ComposerSessionControls.jsx');
  const styles = source('styles/globals.css');

  assert.match(
    styles,
    /\.ace-composer-session-footer\s*\{[^}]*grid-template-columns: minmax\(0, 1fr\) auto;/s,
  );
  assert.match(
    styles,
    /\.ace-composer-context-strip\s*\{[^}]*flex: 1 1 auto;[^}]*overflow-x: auto;/s,
  );
  assert.match(
    styles,
    /\.ace-composer-session-right\s*\{[^}]*flex-shrink: 0;/s,
  );
  assert.match(
    styles,
    /\.ace-composer-permission-control,[\s\S]*?\.ace-composer-model-control\s*\{[^}]*min-width: 28px;[^}]*flex: 0 1 auto;[^}]*overflow: visible;/,
  );
  assert.match(
    component,
    /data-composer-control="permission"\s+className="ace-composer-permission-control relative min-w-0"/,
  );
  assert.match(
    component,
    /data-composer-control="model"\s+className="ace-composer-model-control relative min-w-0"/,
  );
  assert.doesNotMatch(styles, /@container \(max-width: 560px\)/);
  assert.match(styles, /\.ace-composer-adaptive-chip\s*\{[^}]*min-width: 28px;[^}]*overflow: hidden;/s);
  assert.doesNotMatch(styles, /@container \(max-width: 410px\)/);
});

run('chat composer docks the git pill below the input without overlapping it', () => {
  const chatView = source('components/ChatView.jsx');
  const pill = source('components/GitSessionPill.jsx');
  const styles = source('styles/globals.css');
  const inputBar = source('components/InputBar.jsx');

  assert.match(chatView, /className="ace-composer-dock"/);
  assert.match(
    chatView,
    /<div className="ace-composer-dock"[^>]*>[\s\S]*<InputBar[\s\S]*<GitSessionPill[\s\S]*<\/div>/,
  );
  assert.match(pill, /ace-git-pill-bar/);
  assert.doesNotMatch(pill, /-mt-1\.5|-mt-\[|margin-top:\s*-/);
  assert.match(
    styles,
    /\.ace-composer-dock\s*\{[^}]*z-index: 30;[^}]*flex-shrink: 0;/s,
  );
  assert.match(
    styles,
    /\.ace-composer-dock \.ace-inputbar-layer\s*\{[^}]*z-index: auto;/s,
  );
  assert.match(inputBar, /'ace-composer-card relative bg-surface transition'/);
  assert.doesNotMatch(inputBar, /focus-within:ring-2|border-\[1\.5px\]/);
});

run('composer permission and model selectors share a 13px label size', () => {
  const styles = source('styles/globals.css');

  assert.match(
    styles,
    /\.ace-composer-control-button\s*\{[^}]*font-size: 13px;/s,
  );
});

run('model selector leaves enough line height for lowercase descenders', () => {
  const styles = source('styles/globals.css');

  assert.match(
    styles,
    /\.ace-composer-model-label\s*\{[^}]*line-height: 1\.5;/s,
  );
});

run('composer footer text keeps a metric-safe line height on Linux CJK fonts', () => {
  const styles = source('styles/globals.css');

  // Linux 上 Noto Sans CJK 等字体的字体框高于 1em;line-height: 1 会让
  // overflow: hidden 容器裁掉文字底部(目标 / 蜂群模式 / 完全访问权限)。
  assert.match(
    styles,
    /\.ace-composer-adaptive-chip\s*\{[^}]*line-height: 1\.5;/s,
  );
  assert.match(
    styles,
    /\.ace-composer-control-button\s*\{[^}]*line-height: 1\.5;/s,
  );
});

run('git pill fits tall fonts without growing taller', () => {
  // 触发场景:新会话输入框下方的分支 / worktree 胶囊,分支名带中文或 g、y、p 这类
  // 下伸字母,系统字体是 Linux 上的 Noto Sans CJK(字体框约 1.45em)。
  // 期望行为:文字所在的行高不低于字体框(1.5),同时胶囊外高与改动前一致。
  // 回归表现:行高 1.2 时下伸部分被裁掉约 1.3px;只把行高加到 1.5 而不减内边距,
  // 胶囊在所有平台从约 25px 变成约 29px。12px 字号下 1.5 - 1.2 = 3.6px,
  // 正好由上下各减 2px 的内边距(py-1 → py-0.5)抵掉。
  const styles = source('styles/globals.css');
  const pill = source('components/GitSessionPill.jsx');

  assert.match(styles, /\.ace-git-pill\s*\{[^}]*line-height: 1\.5;/s);
  assert.equal(pill.match(/px-2\.5 py-0\.5 /g)?.length, 2);
  assert.doesNotMatch(pill, /px-2\.5 py-1 /);
});

run('no truncated label squeezes its line box down to the font size', () => {
  // 触发场景:同一个元素既用 truncate(overflow: hidden)又用 leading-none
  // (line-height: 1)。这时元素高度只有 1em,而字体框普遍高于 1em
  // (Segoe UI 约 1.33em,Noto Sans CJK 约 1.45em),超出的部分被自己裁掉。
  // 期望行为:会截断的文字不把行高压到 1,固定高度交给外层容器。
  // 回归表现:侧栏版本号是预发布版本(如 v1.0.35-pre.1)时,p 的下伸部分被裁掉
  // 约 1.7px,Windows 上同样出现。
  // 输入框里的引用卡片是另一种写法:leading-none 在 24px 高的卡片上,truncate 在
  // 里面的文字上,行高靠继承传下去,结果一样(文字底部被裁约 1.7px),单独断言。
  const inputBar = source('components/InputBar.jsx');
  assert.equal(inputBar.match(/"group h-6 max-w-\[260px\] [^"]*"/g)?.length, 2);
  assert.doesNotMatch(inputBar, /"group h-6 max-w-\[260px\] [^"]*leading-none[^"]*"/);

  const componentsDir = path.join(srcRoot, 'components');
  const offenders = [];
  for (const entry of fs.readdirSync(componentsDir, { recursive: true })) {
    if (!String(entry).endsWith('.jsx')) continue;
    const text = fs.readFileSync(path.join(componentsDir, String(entry)), 'utf8');
    for (const literal of text.matchAll(/(["'`])([^"'`\n]*)\1/g)) {
      const tokens = literal[2].split(/\s+/);
      if (tokens.includes('truncate') && tokens.includes('leading-none')) {
        offenders.push(`${entry}: ${literal[2]}`);
      }
    }
  }
  assert.deepEqual(offenders, []);
});

run('model settings and refresh use independent model-menu header actions', () => {
  const component = source('components/ComposerSessionControls.jsx');
  const styles = source('styles/globals.css');

  expectInOrder(component, [
    'ace-composer-model-menu-header',
    'ace-composer-model-settings',
    '<VsIcon name="settings"',
    '<span>模型设置</span>',
    'onRefreshModels &&',
    'aria-label="刷新模型列表"',
    'ace-composer-model-options',
  ]);
  assert.doesNotMatch(component, /<span>选择模型<\/span>/);
  assert.match(component, /const openModelSettings = \(\) => \{\s+setOpenMenu\(''\);\s+onOpenModelSettings\?\.\(\);\s+\};/s);
  assert.match(
    styles,
    /\.ace-composer-model-settings\s*\{[^}]*align-self: stretch;[^}]*flex: 1 1 auto;/s,
  );
  assert.match(
    styles,
    /\.ace-composer-model-settings\s*\{[^}]*color: var\(--ace-fg-2\);[^}]*transition: color 0\.14s ease;/s,
  );
  assert.match(
    styles,
    /\.ace-composer-model-settings:hover\s*\{[^}]*color: var\(--ace-fg\);[^}]*\}/s,
  );
  assert.doesNotMatch(
    styles,
    /\.ace-composer-model-settings:hover\s*\{[^}]*background:/s,
  );
});

run('main and side composer variants deep-link model settings through the app callback', () => {
  const app = source('App.jsx');
  const chatView = source('components/ChatView.jsx');
  const callbackProps = chatView.match(/^\s+onOpenModelSettings,$/gm) || [];

  assert.equal(callbackProps.length, 2);
  // 悬浮窗口会挡住设置页,先收起再打开;停靠在详情面板页签里时不挡,不收。
  assert.match(chatView, /onOpenModelSettings: onOpenModelSettings \? \(\) => \{[\s\S]{0,120}?if \(!sideChatDocked\) sideChat\.close\(\);\s+onOpenModelSettings\(\);/);
  assert.match(app, /onOpenModelSettings=\{\(\) => openSettingsSection\('models'\)\}/);
});

run('active refresh forces model reload while home refresh keeps defaults-only behavior', () => {
  const chatView = source('components/ChatView.jsx');

  // 触发场景:活动会话点击既有刷新控件;期望刷新列表并 POST 当前会话重载。
  // 旧缺陷只调用 side-effect-free GET,所以模型配置实际上没有生效。
  assert.match(
    chatView,
    /targetSid\s*\? \[api\.listModels\(true\), api\.reloadSessionModel\(targetSid\)\]\s*: \[api\.listModels\(true\), api\.getDefaultModel\(\), api\.getDefaultPermissionMode\(\)\]/s,
  );
  assert.match(chatView, /setModelState\(normalizeModelState\(stateResult\.value\?\.model_state\)\)/);
  assert.match(chatView, /模型配置刷新失败:/);

  // 触发场景:首页没有 session id;期望仍只刷新模型列表、默认模型和权限,
  // 不能创建会话或调用 session reload。
  const refreshBody = chatView.match(/const refreshSessionModels = useStableCallback\(async \(\) => \{([\s\S]*?)\n  \}, \[api,/s)?.[1] || '';
  assert.match(refreshBody, /api\.getDefaultModel\(\)/);
  assert.match(refreshBody, /api\.getDefaultPermissionMode\(\)/);
  assert.doesNotMatch(refreshBody, /createSession|switchModel/);
});

run('compressed composer controls retain the model name while other controls use icons', () => {
  const component = source('components/ComposerSessionControls.jsx');
  const styles = source('styles/globals.css');

  assert.match(component, /function ComposerSelectionTag/);
  assert.match(component, /<ProviderIcon\s+provider=\{modelMenu\.selectedOption\}\s+size="sm"\s+className="ace-composer-model-glyph"/s);
  assert.match(component, /<ProviderIcon provider=\{item\} size="sm" \/>/);
  assert.match(component, /<span className="min-w-0 flex-1 truncate text-\[12px\]">\{item\.label\}<\/span>[\s\S]*?item\.active && <VsIcon name="ok"/);
  assert.match(component, /ace-composer-adaptive-content ace-composer-permission-label/);
  assert.match(component, /ace-composer-adaptive-content ace-composer-model-label/);
  assert.match(component, /function useAdaptiveComposerControls\(rootRef, measureKey\)[\s\S]*?new ResizeObserver\(schedule\)/s);
  assert.match(component, /const compactOrder = \['permission', 'expert-pending', 'expert', 'swarm-mode', 'goal', 'reasoning', 'model'\]/);
  assert.match(component, /content\.scrollWidth > content\.clientWidth \+ 1/);
  assert.match(component, /root\.setAttribute\('data-ultra-compact', 'true'\)/);
  assert.match(component, /window\.addEventListener\('resize', schedule\)/);
  assert.match(component, /data-adaptive-composer-control="true"\s+data-compact=\{compactControls\.has\('model'\) \? 'true' : 'false'\}\s+data-composer-control="model"/);
  assert.match(styles, /\[data-adaptive-composer-control="true"\]\[data-compact="true"\]:not\(\[data-composer-control="model"\]\)\s*\{[^}]*width: var\(--ace-composer-min-target, 28px\) !important;[^}]*max-width: var\(--ace-composer-min-target, 28px\) !important;/s);
  assert.match(styles, /@media \(pointer: coarse\)\s*\{[^@]*--ace-composer-min-target: 44px;/s);
  assert.match(styles, /data-ultra-compact="true"[^}]*data-composer-control="token-budget"[^}]*\{\s*display: none;/s);
  assert.match(styles, /\.ace-composer-adaptive-chip\[data-compact="true"\] \.ace-composer-adaptive-content\s*\{[^}]*display: none;/s);
  assert.match(styles, /\.ace-composer-permission-control\[data-compact="true"\] \.ace-composer-adaptive-content\s*\{[^}]*display: none;/s);
  assert.doesNotMatch(styles, /\.ace-composer-model-control\[data-compact="true"\] \.ace-composer-adaptive-content\s*\{[^}]*display: none;/s);
  assert.match(styles, /\.ace-composer-model-glyph\s*\{[^}]*display: inline-flex;/s);
  assert.match(styles, /\.ace-composer-model-control\[data-compact="true"\] \.ace-composer-model-chevron\s*\{[^}]*display: none;/s);
  assert.doesNotMatch(styles, /\.ace-composer-model-(?:label|button)\s*\{[^}]*max-width:/s);
  assert.match(component, /const modelLabel = accountModelLabel\(selectedModelName \|\| modelMenu\.selectedOption\?\.name \|\| modelMenu\.displayLabel/);
  assert.match(component, /aria-label=\{modelMenu\.displayLabel\}/);
  assert.match(component, /layoutRect\(element\)\.width - overflowWidth\(\)/);
  // 触发场景:侧边聊天窗口打开时从顶栏按钮缩放出来,动画期间底栏重新测量。
  // 期望行为:读数先除以外层缩放换回布局像素,与 gap / padding 等 CSS 像素同单位比较。
  // 回归:混着比会把宽裕的底栏判成太挤,停在堆叠布局,模型按钮被拉成整行大按钮。
  const adaptive = component.slice(
    component.indexOf('function useAdaptiveComposerControls'),
    component.indexOf('function PermissionShieldIcon'),
  );
  assert.match(component, /function composerLayoutScale\(root\)[\s\S]*?getComputedStyle\(root\)\.width/);
  assert.match(adaptive, /const scale = composerLayoutScale\(root\)/);
  assert.doesNotMatch(
    adaptive.replace(/const layoutRect = [\s\S]*?\n {6}\};/, ''),
    /\b(?:element|rect|item)\.getBoundingClientRect\(\)\.(?:width|left|right)/,
  );
});

run('removable composer chips share the same icon and label scale', () => {
  const component = source('components/ComposerSessionControls.jsx');
  const styles = source('styles/globals.css');

  assert.equal((component.match(/<ComposerSelectionTag\s/g) || []).length, 4);
  assert.match(component, /<VsIcon name="Goal" size=\{16\}/);
  assert.match(component, /<SwarmModeIcon size=\{16\}/);
  assert.match(component, /<VsIcon name="expert" size=\{16\}/);
  assert.match(component, /<VsIcon name="running" size=\{16\}/);
  assert.match(styles, /\.ace-composer-adaptive-chip\s*\{[^}]*font-size: 13px;/s);
  assert.doesNotMatch(component, /\{expertType === 'team' \? '专家团' : '专家'\}\s*<\/span>/);
  assert.equal((component.match(/<VsIcon name="close" size=\{16\} className="ace-composer-chip-remove"/g) || []).length, 1);
});

run('composer popup menus escape the clipped chat column', () => {
  const component = source('components/ComposerSessionControls.jsx');
  const anchored = source('components/AnchoredMenu.jsx');
  const styles = source('styles/globals.css');

  // 触发场景:左侧栏和右侧面板都开着,对话栏比模型菜单(304 / 348px)还窄时打开模型菜单。
  // 期望行为:权限、模型、思考深度三个上拉菜单都经 AnchoredMenu 挂到 body,按按钮位置 fixed 定位,
  //           整个菜单浮在侧栏之上。
  // 回归:2026-12-16 菜单是底栏里的 absolute 元素,对话区外层 overflow: hidden 把伸出对话栏的
  //       左半截裁掉,看起来像被左侧栏盖住。
  assert.equal((component.match(/<AnchoredMenu\s/g) || []).length, 3);
  assert.match(component, /<AnchoredMenu\s+anchorRef=\{permissionAnchorRef\}/);
  assert.match(component, /<AnchoredMenu\s+anchorRef=\{modelAnchorRef\}[\s\S]*?width=\{grouped \? 348 : 304\}[\s\S]*?minPreferredSpace=\{160\}[\s\S]*?align="end"[\s\S]*?topBoundary=".ace-topbar"/);
  assert.doesNotMatch(component, /document\.addEventListener\('pointerdown'/);
  assert.doesNotMatch(styles, /\.ace-composer-popup\s*\{[^}]*position:/s);
  assert.match(anchored, /createPortal\(/);

  // 触发场景:登录账号后模型菜单带搜索框,打开菜单后直接打字过滤。
  // 期望行为:焦点落在标了 data-menu-initial-focus 的搜索框而不是第一个按钮;
  //           框内的方向键 / Home / End 仍归输入框。没有标记的菜单照旧聚焦第一个按钮。
  // 回归:菜单刚挂上时是 visibility: hidden,autoFocus 无效,焦点被交给第一个按钮(刷新)。
  assert.match(component, /<input data-menu-initial-focus type="search" aria-label="搜索模型"/);
  assert.match(anchored, /\(menu\.querySelector\('\[data-menu-initial-focus\]'\) \|\| buttons\(\)\[0\]\)\?\.focus/);
  assert.match(anchored, /if \(document\.activeElement\.matches\(TEXT_ENTRY\)\) return;/);
  // 复选框、滑块等不是文字输入,方向键仍用来在菜单项之间移动。
  assert.doesNotMatch(anchored, /const TEXT_ENTRY = [^;]*input[,'\s]/);

  // 触发场景:窗口矮,模型列表放不下。
  // 期望行为:只压缩列表,标题行和「配置自定义模型」不随列表滚走(要压过 .ace-anchored-menu 的 overflow-y)。
  assert.match(styles, /\.ace-composer-popup\.ace-composer-model-menu\s*\{[^}]*display: flex;[^}]*flex-direction: column;[^}]*overflow: hidden;/s);
  assert.match(styles, /\.ace-composer-model-menu \.ace-composer-model-options\s*\{[^}]*min-height: 0;/s);
});
