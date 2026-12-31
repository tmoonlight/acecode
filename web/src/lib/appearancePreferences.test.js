import assert from 'node:assert/strict';
import {
  appearanceBootstrapPreferences,
  appearancePreferencesToApi,
  createAppearancePersistenceController,
  effectiveAppearanceTheme,
  initialAppearancePreferences,
  normalizeAppearancePreferences,
  parseAppearancePreferences,
  systemThemeFallback,
} from './appearancePreferences.js';

// 主题风格与动效开关的默认值:空风格 = 主题的第一个风格,动效默认开;子代理头像默认是花瓣;
// 输入框默认显示预测消息、回复中 Enter 插话(与加这两项设置之前的行为一致);侧边聊天保留半小时;
// 代码明暗默认跟随主题;天气效果默认只在新建任务首页;首页标题两段默认空(= 内置文案)。
const THEME_STYLE_DEFAULTS = Object.freeze({
  themeVariant: '', themeEffects: true, weatherPlacement: 'home', themeSounds: true, subagentAvatarStyle: 'geometric',
  followUpPrompts: true, homeIntentPrompts: true, newSessionLastModel: true, busySendMode: 'steer', confirmMessageEdit: true, nextStepBox: true, showThinking: false, sideChatRetention: '30m', codeTheme: 'auto',
  homeTitleNoWorkspace: '', homeTitleWorkspace: '', homeIconHidden: false, homeIconSize: 48, homeIconShape: 'fit',
});

async function run(name, fn) {
  try {
    await fn();
    console.log(`[pass] ${name}`);
  } catch (error) {
    console.error(`[fail] ${name}`);
    throw error;
  }
}

await run('failed automatic theme persistence silently restores the original new or upgraded appearance', async () => {
  for (const colorTheme of ['blue', 'orange', 'ai-existing']) {
    const initial = { theme: 'system', colorTheme, fontSize: 'large', sidebarSessionTime: false, messageAutoCollapse: true, ...THEME_STYLE_DEFAULTS };
    const applied = [], errors = [], saves = [];
    const expected = appearancePreferencesToApi(initial);
    const controller = createAppearancePersistenceController({ initial,
      apply: (value) => applied.push(value), save: async (payload) => {
        saves.push(payload);
        throw new Error('disk full');
      },
      onError: (error) => errors.push(error),
    });
    await controller.change({ colorTheme: 'national-day-2026' }, { silent: true, expectedAppearance: expected });
    assert.deepEqual(saves[0].expected_appearance, expected);
    assert.deepEqual(controller.current(), initial);
    assert.deepEqual(applied.at(-1), initial);
    assert.deepEqual(errors, []);
  }
});

await run('appearance defaults preserve system preference, blue, and medium', () => {
  const darkScope = { matchMedia: () => ({ matches: true }) };
  assert.equal(systemThemeFallback(darkScope), 'dark');
  assert.equal(effectiveAppearanceTheme('system', darkScope), 'dark');
  assert.deepEqual(normalizeAppearancePreferences({}, darkScope), {
    theme: 'system',
    colorTheme: 'blue',
    fontSize: 'medium',
    // 侧栏时间是产品默认开的显示项:空输入必须归一成 true,否则升级用户
    // 一进来就发现时间列没了。
    sidebarSessionTime: true, messageAutoCollapse: true, ...THEME_STYLE_DEFAULTS,
  });
  // 只有显式 false 才关;缺键、null、非布尔值都按开处理,免得旧 daemon 的
  // 半截报文把这一列意外关掉。
  assert.equal(
    normalizeAppearancePreferences({ sidebar_session_time: false }, darkScope).sidebarSessionTime,
    false,
  );
  assert.equal(
    normalizeAppearancePreferences({ sidebar_session_time: null }, darkScope).sidebarSessionTime,
    true,
  );
});

await run('desktop bootstrap is normalized before first render', () => {
  const scope = {
    __ACECODE_APPEARANCE__: {
      theme: 'light',
      color_theme: 'orange',
      font_size: 'large',
    },
    matchMedia: () => ({ matches: true }),
  };
  assert.deepEqual(initialAppearancePreferences(scope), {
    theme: 'light',
    colorTheme: 'orange',
    fontSize: 'large',
    sidebarSessionTime: true, messageAutoCollapse: true, ...THEME_STYLE_DEFAULTS,
  });
  assert.deepEqual(appearanceBootstrapPreferences(scope), {
    theme: 'light',
    colorTheme: 'orange',
    fontSize: 'large',
    sidebarSessionTime: true, messageAutoCollapse: true, ...THEME_STYLE_DEFAULTS,
  });
});

await run('canonical parser rejects incomplete legacy daemon payloads', () => {
  assert.equal(parseAppearancePreferences({ show_acecode_avatar: false }), null);
  assert.equal(parseAppearancePreferences({
    theme: 'dark',
    color_theme: 'green',
    font_size: 'large',
  }), null);
});

await run('API serialization sends a complete compatibility snapshot', () => {
  assert.deepEqual(appearancePreferencesToApi({
    theme: 'dark',
    colorTheme: 'orange',
    fontSize: 'small',
  }), {
    show_acecode_avatar: false,
    theme: 'dark',
    color_theme: 'orange',
    font_size: 'small',
    sidebar_session_time: true,
    message_auto_collapse: true,
    theme_variant: '',
    theme_effects: true,
    theme_sounds: true,
    weather_placement: 'home',
    subagent_avatar_style: 'geometric',
    follow_up_prompts: true,
    home_intent_prompts: true,
    new_session_last_model: true,
    busy_send_mode: 'steer',
    confirm_message_edit: true,
    next_step_box: true,
    show_thinking: false,
    side_chat_retention: '30m',
    code_theme: 'auto',
    home_title_no_workspace: '',
    home_title_workspace: '',
    home_icon_hidden: false,
    home_icon_size: 48,
    home_icon_shape: 'fit',
  });
});

await run('startup restores each saved theme without rewriting preferences', () => {
  for (const colorTheme of ['blue', 'orange', 'new-year-2027', 'national-day-2026', 'eva-01', 'ai-existing']) {
    const applied = [], saves = [];
    const controller = createAppearancePersistenceController({
      initial: { theme: 'system', colorTheme: 'blue', fontSize: 'medium' },
      apply: (value) => applied.push(value),
      save: async (value) => { saves.push(value); return value; },
    });
    assert.equal(controller.restore({ theme: 'dark', color_theme: colorTheme, font_size: 'large' }), true);
    assert.equal(controller.current().colorTheme, colorTheme);
    assert.equal(controller.current().theme, 'dark');
    assert.equal(controller.current().fontSize, 'large');
    assert.equal(applied.at(-1).colorTheme, colorTheme);
    assert.deepEqual(saves, []);
  }
});

await run('canonical restore wins only before a local user mutation', async () => {
  const applied = [];
  const controller = createAppearancePersistenceController({
    initial: { theme: 'light', colorTheme: 'blue', fontSize: 'medium' },
    apply: (value) => applied.push(value),
    save: async (value) => value,
  });
  assert.equal(controller.restore({
    theme: 'dark',
    color_theme: 'orange',
    font_size: 'large',
  }), true);
  await controller.change({ fontSize: 'small' });
  assert.equal(controller.restore({
    theme: 'light',
    color_theme: 'blue',
    font_size: 'medium',
  }), false);
  assert.deepEqual(controller.current(), {
    theme: 'dark',
    colorTheme: 'orange',
    fontSize: 'small',
    sidebarSessionTime: true, messageAutoCollapse: true, ...THEME_STYLE_DEFAULTS,
  });
  assert.equal(applied.length, 3);
});

await run('color and font changes preserve a canonical system theme preference', async () => {
  const calls = [];
  const controller = createAppearancePersistenceController({
    initial: { theme: 'system', colorTheme: 'blue', fontSize: 'medium' },
    apply: () => {},
    save: async (value) => {
      calls.push(value);
      return value;
    },
  });
  await controller.change({ colorTheme: 'orange', fontSize: 'large' });
  assert.equal(calls[0].theme, 'system');
  assert.deepEqual(controller.confirmed(), {
    theme: 'system',
    colorTheme: 'orange',
    fontSize: 'large',
    sidebarSessionTime: true, messageAutoCollapse: true, ...THEME_STYLE_DEFAULTS,
  });
});

await run('failed latest save rolls back to the last confirmed appearance', async () => {
  const applied = [];
  const errors = [];
  const controller = createAppearancePersistenceController({
    initial: { theme: 'light', colorTheme: 'blue', fontSize: 'medium' },
    apply: (value) => applied.push(value),
    save: async () => { throw new Error('disk full'); },
    onError: (error) => errors.push(error.message),
  });
  await controller.change({ theme: 'dark', colorTheme: 'orange' });
  assert.deepEqual(applied, [
    { theme: 'dark', colorTheme: 'orange', fontSize: 'medium', sidebarSessionTime: true, messageAutoCollapse: true, ...THEME_STYLE_DEFAULTS },
    { theme: 'light', colorTheme: 'blue', fontSize: 'medium', sidebarSessionTime: true, messageAutoCollapse: true, ...THEME_STYLE_DEFAULTS },
  ]);
  assert.deepEqual(errors, ['disk full']);
});

await run('rapid changes serialize saves and keep the newest snapshot', async () => {
  const calls = [];
  const releases = [];
  const controller = createAppearancePersistenceController({
    initial: { theme: 'light', colorTheme: 'blue', fontSize: 'medium' },
    apply: () => {},
    save: (value) => {
      calls.push(value);
      return new Promise((resolve) => releases.push(() => resolve(value)));
    },
  });
  controller.change({ theme: 'dark' });
  controller.change({ colorTheme: 'orange' });
  await Promise.resolve();
  assert.equal(calls.length, 1);
  releases.shift()();
  await new Promise((resolve) => setImmediate(resolve));
  assert.equal(calls.length, 2);
  releases.shift()();
  await controller.idle();
  assert.deepEqual(controller.confirmed(), {
    theme: 'dark',
    colorTheme: 'orange',
    fontSize: 'medium',
    sidebarSessionTime: true, messageAutoCollapse: true, ...THEME_STYLE_DEFAULTS,
  });
});

const deferred = () => { let resolve; const promise = new Promise((r) => { resolve = r; }); return { promise, resolve }; };
const deletionTick = () => new Promise((resolve) => setImmediate(resolve));
const localAppearance = { theme: 'dark', colorTheme: 'ai-night', fontSize: 'medium', sidebarSessionTime: true, messageAutoCollapse: true, ...THEME_STYLE_DEFAULTS };

await run('消息自动折叠缺省开启，关闭值经启动注入、API、其它偏好修改后保持', async () => {
  const canonical = { theme: 'system', color_theme: 'blue', font_size: 'medium', message_auto_collapse: false };
  assert.equal(normalizeAppearancePreferences({}).messageAutoCollapse, true);
  assert.equal(normalizeAppearancePreferences({ message_auto_collapse: 'false' }).messageAutoCollapse, true);
  assert.equal(initialAppearancePreferences({ __ACECODE_APPEARANCE__: canonical }).messageAutoCollapse, false);
  assert.equal(parseAppearancePreferences(canonical).messageAutoCollapse, false);
  const saves = [];
  const controller = createAppearancePersistenceController({
    initial: {}, apply: () => {}, save: async (value) => { saves.push(value); return value; },
  });
  assert.equal(controller.restore(canonical), true);
  await controller.change({ fontSize: 'large' });
  assert.equal(saves[0].message_auto_collapse, false);
  assert.equal(controller.confirmed().messageAutoCollapse, false);
  await controller.change({ messageAutoCollapse: true });
  assert.equal(saves.at(-1).message_auto_collapse, true);
});

// 场景:设置 > 外观 > 子代理头像(花瓣 / 像素小人),和主题、字号一样存在 daemon 配置里。
// 期望:缺省是 geometric(花瓣);不认识的值按 geometric;pixel 经桌面版启动注入、接口返回都能读到;
// 之后改别的外观设置时随整份快照一起发给 daemon,不会被冲回默认;切换时立即生效。
// 旧 daemon 的返回里没有这个键:按 geometric 处理,不能把整份外观偏好判成无效(那会连主题一起丢)。
await run('子代理头像缺省是花瓣，像素小人经启动注入、API、其它偏好修改后保持', async () => {
  const canonical = { theme: 'system', color_theme: 'blue', font_size: 'medium', subagent_avatar_style: 'pixel' };
  assert.equal(normalizeAppearancePreferences({}).subagentAvatarStyle, 'geometric');
  assert.equal(normalizeAppearancePreferences({ subagent_avatar_style: 'flower' }).subagentAvatarStyle, 'geometric');
  assert.equal(normalizeAppearancePreferences({ subagentAvatarStyle: 'pixel' }).subagentAvatarStyle, 'pixel');
  assert.equal(initialAppearancePreferences({ __ACECODE_APPEARANCE__: canonical }).subagentAvatarStyle, 'pixel');
  assert.equal(parseAppearancePreferences(canonical).subagentAvatarStyle, 'pixel');
  const legacy = parseAppearancePreferences({ theme: 'dark', color_theme: 'orange', font_size: 'small' });
  assert.equal(legacy.subagentAvatarStyle, 'geometric');
  assert.equal(legacy.theme, 'dark');

  const saves = [];
  const applied = [];
  const controller = createAppearancePersistenceController({
    initial: {}, apply: (value) => applied.push(value.subagentAvatarStyle),
    save: async (value) => { saves.push(value); return value; },
  });
  assert.equal(controller.restore(canonical), true);
  await controller.change({ fontSize: 'large' });
  assert.equal(saves[0].subagent_avatar_style, 'pixel');
  assert.equal(controller.confirmed().subagentAvatarStyle, 'pixel');
  const switching = controller.change({ subagentAvatarStyle: 'geometric' });
  assert.equal(applied.at(-1), 'geometric');
  await switching;
  assert.equal(saves.at(-1).subagent_avatar_style, 'geometric');
  assert.equal(saves.at(-1).font_size, 'large');
});

// 场景:设置 > 外观 > 天气效果的「显示位置」(首页 / 会话页 / 都显示),存在 daemon 配置里。
// 期望:缺省、不认识的值、旧 daemon 不返回这个键时都是 home(只在首页);both 经启动注入和接口都能读到,
// 改别的外观设置时随整份快照一起发出,不会被冲回默认;切换立即生效。
await run('天气显示位置缺省只在首页，选择经启动注入、API、其它偏好修改后保持', async () => {
  const canonical = { theme: 'system', color_theme: 'blue', font_size: 'medium', weather_placement: 'both' };
  assert.equal(normalizeAppearancePreferences({}).weatherPlacement, 'home');
  assert.equal(normalizeAppearancePreferences({ weather_placement: 'none' }).weatherPlacement, 'home');
  assert.equal(parseAppearancePreferences({ theme: 'dark', color_theme: 'orange', font_size: 'small' }).weatherPlacement, 'home');
  assert.equal(initialAppearancePreferences({ __ACECODE_APPEARANCE__: canonical }).weatherPlacement, 'both');

  const saves = [];
  const applied = [];
  const controller = createAppearancePersistenceController({
    initial: {}, apply: (value) => applied.push(value.weatherPlacement),
    save: async (value) => { saves.push(value); return value; },
  });
  assert.equal(controller.restore(canonical), true);
  await controller.change({ fontSize: 'large' });
  assert.equal(saves[0].weather_placement, 'both');
  const switching = controller.change({ weatherPlacement: 'session' });
  assert.equal(applied.at(-1), 'session');
  await switching;
  assert.equal(saves.at(-1).weather_placement, 'session');
  assert.equal(controller.confirmed().weatherPlacement, 'session');
});

// 场景:设置 > 外观 > 首页「标题」填了自己的两段文字;桌面版启动注入、daemon 返回都带着它们。
// 期望:缺省两段都是空串(首页显示内置文案);启动注入的文字直接生效(首页第一帧不闪默认标题);
// 之后改字号这类别的设置,保存的整份快照里仍带着原文字;带换行的值按与 daemon 相同的规则清理;
// 旧 daemon 不返回这两个键时不影响解析,按空串处理。
await run('首页标题缺省为空，经启动注入、API、其它偏好修改后保持', async () => {
  assert.equal(normalizeAppearancePreferences({}).homeTitleNoWorkspace, '');
  assert.equal(normalizeAppearancePreferences({}).homeTitleWorkspace, '');
  assert.equal(normalizeAppearancePreferences({ home_title_workspace: '在\n{workspace}' }).homeTitleWorkspace, '在 {workspace}');
  assert.equal(parseAppearancePreferences({ theme: 'dark', color_theme: 'orange', font_size: 'small' }).homeTitleWorkspace, '');
  const canonical = {
    theme: 'system', color_theme: 'blue', font_size: 'medium',
    home_title_no_workspace: '今天做点什么', home_title_workspace: '{workspace} 里做什么',
  };
  assert.equal(initialAppearancePreferences({ __ACECODE_APPEARANCE__: canonical }).homeTitleNoWorkspace, '今天做点什么');

  const saves = [];
  const controller = createAppearancePersistenceController({
    initial: {}, apply: () => {},
    save: async (value) => { saves.push(value); return value; },
  });
  assert.equal(controller.restore(canonical), true);
  await controller.change({ fontSize: 'large' });
  assert.equal(saves[0].home_title_no_workspace, '今天做点什么');
  assert.equal(saves[0].home_title_workspace, '{workspace} 里做什么');
  await controller.change({ homeTitleWorkspace: '' });
  assert.equal(saves.at(-1).home_title_workspace, '');
  assert.equal(saves.at(-1).home_title_no_workspace, '今天做点什么');
  assert.equal(controller.confirmed().homeTitleWorkspace, '');
});

// 场景:设置 > 外观 > 首页「图标」选了「无」,首页标题上方不画图标。
// 期望:缺省为 false(照常显示主题图标);只有显式 true 才隐藏,旧 daemon 不返回这个键、值不是布尔都按 false;
// 启动注入带着 true 时第一帧就不画图标;之后改字号这类别的设置,整份快照里仍是 true。
await run('首页图标「无」缺省关闭，经启动注入、API、其它偏好修改后保持', async () => {
  assert.equal(normalizeAppearancePreferences({}).homeIconHidden, false);
  assert.equal(normalizeAppearancePreferences({ home_icon_hidden: 'yes' }).homeIconHidden, false);
  const canonical = { theme: 'system', color_theme: 'blue', font_size: 'medium', home_icon_hidden: true };
  assert.equal(initialAppearancePreferences({ __ACECODE_APPEARANCE__: canonical }).homeIconHidden, true);
  const saves = [];
  const controller = createAppearancePersistenceController({
    initial: {}, apply: () => {},
    save: async (value) => { saves.push(value); return value; },
  });
  assert.equal(controller.restore(canonical), true);
  await controller.change({ fontSize: 'large' });
  assert.equal(saves[0].home_icon_hidden, true);
  await controller.change({ homeIconHidden: false });
  assert.equal(saves.at(-1).home_icon_hidden, false);
});

// 场景:设置 > 外观 > 首页「图标」选了自己的图,把尺寸改成 96、裁切改成圆形。
// 期望:缺省 48px / 不裁切,旧 daemon 不返回、值不合规都按缺省;启动注入带着的值第一帧就生效;
// 之后改别的外观设置,整份快照里仍带着这两项;改其中一项不动另一项。
await run('首页图标尺寸与裁切经启动注入、API、其它偏好修改后保持', async () => {
  assert.equal(normalizeAppearancePreferences({}).homeIconSize, 48);
  assert.equal(normalizeAppearancePreferences({}).homeIconShape, 'fit');
  assert.equal(normalizeAppearancePreferences({ home_icon_size: 500, home_icon_shape: 'star' }).homeIconSize, 48);
  assert.equal(normalizeAppearancePreferences({ home_icon_size: 500, home_icon_shape: 'star' }).homeIconShape, 'fit');
  const canonical = { theme: 'system', color_theme: 'blue', font_size: 'medium', home_icon_size: 96, home_icon_shape: 'circle' };
  const initial = initialAppearancePreferences({ __ACECODE_APPEARANCE__: canonical });
  assert.equal(initial.homeIconSize, 96);
  assert.equal(initial.homeIconShape, 'circle');
  const saves = [];
  const controller = createAppearancePersistenceController({
    initial: {}, apply: () => {},
    save: async (value) => { saves.push(value); return value; },
  });
  assert.equal(controller.restore(canonical), true);
  await controller.change({ fontSize: 'large' });
  assert.equal(saves[0].home_icon_size, 96);
  assert.equal(saves[0].home_icon_shape, 'circle');
  await controller.change({ homeIconShape: 'rounded' });
  assert.equal(saves.at(-1).home_icon_shape, 'rounded');
  assert.equal(saves.at(-1).home_icon_size, 96);
  await controller.change({ homeIconSize: 64 });
  assert.equal(saves.at(-1).home_icon_size, 64);
  assert.equal(saves.at(-1).home_icon_shape, 'rounded');
});

await run('消息折叠切换立即更新，保存失败恢复确认值，连续切换按最后选择落盘', async () => {
  const applied = [];
  let fail = true;
  const controller = createAppearancePersistenceController({
    initial: {}, apply: (value) => applied.push(value.messageAutoCollapse),
    save: async (value) => { if (fail) throw new Error('disk full'); return value; },
  });
  const rejected = controller.change({ messageAutoCollapse: false });
  assert.deepEqual(applied, [false]);
  await rejected;
  assert.deepEqual(applied, [false, true]);
  fail = false;
  controller.change({ messageAutoCollapse: false });
  controller.change({ messageAutoCollapse: true });
  controller.change({ messageAutoCollapse: false });
  await controller.idle();
  assert.equal(controller.confirmed().messageAutoCollapse, false);
});

await run('deleting the current theme waits for older writes and rewrites later snapshots referencing it', async () => {
  const firstSave = deferred(), deletion = deferred(), events = [];
  const controller = createAppearancePersistenceController({ initial: localAppearance, apply: () => {}, save: async (value) => {
    events.push(['save', value.color_theme, value.font_size]);
    if (events.length === 1) await firstSave.promise;
    return value;
  } });
  controller.change({ fontSize: 'small' });
  const deleting = controller.removeColorTheme('ai-night', async () => {
    events.push(['delete']);
    await deletion.promise;
    return { id: 'ai-night', deleted: true, ui_preferences: { theme: 'dark', color_theme: 'blue', font_size: 'small' } };
  });
  controller.change({ fontSize: 'large' });
  await deletionTick();
  assert.deepEqual(events, [['save', 'ai-night', 'small']]);
  firstSave.resolve();
  await deletionTick();
  assert.deepEqual(events.at(-1), ['delete']);
  deletion.resolve();
  await deleting;
  await controller.idle();
  assert.deepEqual(events.at(-1), ['save', 'blue', 'large']);
  assert.equal(controller.current().colorTheme, 'blue');
  assert.equal(controller.current().fontSize, 'large');
  assert.equal(controller.confirmed().colorTheme, 'blue');
});

await run('later manual theme choices survive deletion and a subsequent save failure rolls back to blue', async () => {
  for (const failSave of [false, true]) {
    const deleting = deferred(), applied = [];
    const controller = createAppearancePersistenceController({ initial: localAppearance, apply: (value) => applied.push(value), save: async (value) => {
      if (failSave) throw new Error('disk full');
      return value;
    } });
    const removal = controller.removeColorTheme('ai-night', () => deleting.promise);
    const save = controller.change({ colorTheme: 'orange' });
    deleting.resolve({ id: 'ai-night', deleted: true, ui_preferences: { ...localAppearance, colorTheme: 'blue' } });
    await removal;
    assert.equal(applied[0].colorTheme, 'orange');
    await save;
    assert.equal(controller.current().colorTheme, failSave ? 'blue' : 'orange');
    assert.equal(applied.some((value) => value.colorTheme === 'ai-night'), false);
  }
});

await run('failed deletion preserves the theme and does not block later appearance saves', async () => {
  const controller = createAppearancePersistenceController({ initial: localAppearance, apply: () => {}, save: async (value) => value });
  await assert.rejects(controller.removeColorTheme('ai-night', async () => { throw new Error('read only'); }), /read only/);
  assert.deepEqual(controller.current(), localAppearance);
  await controller.change({ fontSize: 'small' });
  assert.equal(controller.confirmed().colorTheme, 'ai-night');
  assert.equal(controller.confirmed().fontSize, 'small');
  await assert.rejects(controller.removeColorTheme('eva-01', () => assert.fail('must not delete built-in')));
});

await run('cleanup pending remains a successful removal and stale bootstrap cannot restore deleted theme', async () => {
  const controller = createAppearancePersistenceController({ initial: localAppearance, apply: () => {}, save: async (value) => value });
  const result = await controller.removeColorTheme('ai-night', async () => ({ id: 'ai-night', deleted: true, cleanup_pending: true }));
  assert.equal(result.cleanup_pending, true);
  assert.equal(controller.current().colorTheme, 'blue');
  assert.equal(controller.restore(localAppearance), false);
  await controller.change({ theme: 'light', colorTheme: 'ai-night' });
  assert.equal(controller.current().colorTheme, 'blue');
});

await run('deleting an inactive theme does not apply the server snapshot over local appearance', async () => {
  const applied = [];
  const controller = createAppearancePersistenceController({ initial: { ...localAppearance, colorTheme: 'orange' }, apply: (value) => applied.push(value), save: async (value) => value });
  await controller.removeColorTheme('ai-night', async () => ({ id: 'ai-night', deleted: true, ui_preferences: { ...localAppearance, colorTheme: 'orange' } }));
  assert.equal(controller.current().colorTheme, 'orange');
  assert.deepEqual(applied, []);
});

// 场景:设置 > 常规 > 输入框 关掉「显示预测消息」、把「后续消息处理方式」改成排队,和外观一样存在 daemon 配置里。
// 期望:缺省是预测开 + steer;不认识的值按默认;接口返回的值能读到;之后改别的外观设置时随整份快照
// 一起发给 daemon,不会被冲回默认。
// 回归防护:桌面版启动注入不带这两项(main.cpp 行数已到上限),旧 daemon 的返回里也没有;
// 缺键必须按默认处理,不能把整份外观偏好判成无效。
await run('输入框设置缺省为预测开与插话，经 API 读回并在其它偏好修改后保持', async () => {
  assert.equal(normalizeAppearancePreferences({}).followUpPrompts, true);
  assert.equal(normalizeAppearancePreferences({}).busySendMode, 'steer');
  assert.equal(normalizeAppearancePreferences({ busy_send_mode: 'later' }).busySendMode, 'steer');
  assert.equal(normalizeAppearancePreferences({ follow_up_prompts: 'off' }).followUpPrompts, true);
  const legacy = parseAppearancePreferences({ theme: 'dark', color_theme: 'orange', font_size: 'small' });
  assert.equal(legacy.theme, 'dark');
  assert.equal(legacy.followUpPrompts, true);
  assert.equal(legacy.busySendMode, 'steer');

  const saved = { theme: 'system', color_theme: 'blue', font_size: 'medium', follow_up_prompts: false, busy_send_mode: 'queue' };
  const saves = [];
  const applied = [];
  const controller = createAppearancePersistenceController({
    initial: {}, apply: (value) => applied.push([value.followUpPrompts, value.busySendMode]),
    save: async (value) => { saves.push(value); return value; },
  });
  assert.equal(controller.restore(saved), true);
  assert.deepEqual(applied.at(-1), [false, 'queue']);
  await controller.change({ fontSize: 'large' });
  assert.equal(saves[0].follow_up_prompts, false);
  assert.equal(saves[0].busy_send_mode, 'queue');
  await controller.change({ busySendMode: 'steer', followUpPrompts: true });
  assert.equal(saves.at(-1).busy_send_mode, 'steer');
  assert.equal(saves.at(-1).follow_up_prompts, true);
  assert.equal(saves.at(-1).font_size, 'large');
});

// 场景:编辑消息的确认框勾了「不再显示」(daemon 的 web_ui.confirm_message_edit)。
// 期望:旧 daemon 不返回这个键时按要确认;关掉后读回为关,随后改别的设置不会被冲回默认。
await run('confirm before editing a message persists with the other preferences', async () => {
  const base = { theme: 'system', color_theme: 'blue', font_size: 'medium' };
  assert.equal(parseAppearancePreferences(base).confirmMessageEdit, true);
  const saves = [];
  const controller = createAppearancePersistenceController({
    initial: {}, apply: () => {}, save: async (value) => { saves.push(value); return value; },
  });
  controller.restore(base);
  await controller.change({ confirmMessageEdit: false });
  await controller.change({ fontSize: 'large' });
  assert.deepEqual(saves.map((value) => value.confirm_message_edit), [false, false]);
});

// 场景:设置 > 常规 > 对话 关掉「任务结束时询问下一步」(daemon 的 web_ui.next_step_box)。
// 期望:旧 daemon 不返回这个键、或值不是布尔时按开;关掉后读回为关,随后改别的设置不会被冲回默认。
await run('the next step box switch persists with the other preferences', async () => {
  const base = { theme: 'system', color_theme: 'blue', font_size: 'medium' };
  assert.equal(parseAppearancePreferences(base).nextStepBox, true);
  assert.equal(normalizeAppearancePreferences({ next_step_box: 'off' }).nextStepBox, true);
  assert.equal(parseAppearancePreferences({ ...base, next_step_box: false }).nextStepBox, false);
  const saves = [];
  const controller = createAppearancePersistenceController({
    initial: {}, apply: () => {}, save: async (value) => { saves.push(value); return value; },
  });
  controller.restore(base);
  await controller.change({ nextStepBox: false });
  await controller.change({ fontSize: 'large' });
  assert.deepEqual(saves.map((value) => value.next_step_box), [false, false]);
});

// 场景:设置 > 常规 > 对话 打开「展示思考过程」(daemon 的 web_ui.show_thinking)。
// 期望:默认关;旧 daemon 不返回这个键、或值不是布尔时也按关(不能照「下一步」开关的
// !== false 写法,那样旧 daemon 会让它变成开);打开后读回为开,随后改别的设置不会被冲回默认。
await run('the show thinking switch defaults off and persists with the other preferences', async () => {
  const base = { theme: 'system', color_theme: 'blue', font_size: 'medium' };
  assert.equal(parseAppearancePreferences(base).showThinking, false);
  assert.equal(normalizeAppearancePreferences({ show_thinking: 'on' }).showThinking, false);
  assert.equal(parseAppearancePreferences({ ...base, show_thinking: true }).showThinking, true);
  const saves = [];
  const controller = createAppearancePersistenceController({
    initial: {}, apply: () => {}, save: async (value) => { saves.push(value); return value; },
  });
  controller.restore(base);
  await controller.change({ showThinking: true });
  await controller.change({ fontSize: 'large' });
  assert.deepEqual(saves.map((value) => value.show_thinking), [true, true]);
});

// 场景:设置 > 常规 > 输入框 关掉「生成首页任务建议」(daemon 的 web_ui.home_intent_prompts)。
// 期望:缺省与非布尔值都按开(旧 daemon 不返回这个键);关掉后读回为关,随后改别的外观设置时
// 一起发给 daemon,不会被冲回默认。
// 回归防护:这个开关是用户为了「什么都不做也扣费」要的,被冲回默认等于又开始生成。
await run('首页任务建议开关缺省为开，关掉后在其它偏好修改时保持', async () => {
  assert.equal(normalizeAppearancePreferences({}).homeIntentPrompts, true);
  assert.equal(normalizeAppearancePreferences({ home_intent_prompts: 'off' }).homeIntentPrompts, true);
  assert.equal(parseAppearancePreferences({ theme: 'dark', color_theme: 'orange', font_size: 'small' }).homeIntentPrompts, true);
  const saves = [];
  const controller = createAppearancePersistenceController({
    initial: {}, apply: () => {},
    save: async (value) => { saves.push(value); return value; },
  });
  assert.equal(controller.restore({ theme: 'system', color_theme: 'blue', font_size: 'medium', home_intent_prompts: false }), true);
  await controller.change({ fontSize: 'large' });
  assert.equal(saves.at(-1).home_intent_prompts, false);
  await controller.change({ homeIntentPrompts: true });
  assert.equal(saves.at(-1).home_intent_prompts, true);
  assert.equal(saves.at(-1).font_size, 'large');
});

// 场景:设置 > 常规 > 输入框 关掉「新会话沿用上次选择的模型」(daemon 的 web_ui.new_session_last_model)。
// 期望:缺省与非布尔值都按开(旧 daemon、桌面版启动注入都不带这个键);关掉后读回为关,
// 随后改别的外观设置时一起发给 daemon,不会被冲回默认。
// 回归防护:被冲回默认 = 用户关掉后新会话又悄悄沿用上次的模型。
await run('新会话沿用上次模型开关缺省为开，关掉后在其它偏好修改时保持', async () => {
  assert.equal(normalizeAppearancePreferences({}).newSessionLastModel, true);
  assert.equal(normalizeAppearancePreferences({ new_session_last_model: 'off' }).newSessionLastModel, true);
  assert.equal(parseAppearancePreferences({ theme: 'dark', color_theme: 'orange', font_size: 'small' }).newSessionLastModel, true);
  const saves = [];
  const controller = createAppearancePersistenceController({
    initial: {}, apply: () => {},
    save: async (value) => { saves.push(value); return value; },
  });
  assert.equal(controller.restore({ theme: 'system', color_theme: 'blue', font_size: 'medium', new_session_last_model: false }), true);
  assert.equal(controller.current().newSessionLastModel, false);
  await controller.change({ fontSize: 'large' });
  assert.equal(saves.at(-1).new_session_last_model, false);
  await controller.change({ newSessionLastModel: true });
  assert.equal(saves.at(-1).new_session_last_model, true);
  assert.equal(saves.at(-1).font_size, 'large');
});

// 场景:设置 > 常规 > 侧边聊天保留时间选「永久」,值存在 daemon 的 web_ui.side_chat_retention 里。
// 期望:缺省与不认识的值(含旧版本的分钟数)按半小时;接口返回的值能读到;之后改别的外观设置时
// 随整份快照一起发给 daemon,不会被冲回默认。
// 回归防护:桌面版启动注入与旧 daemon 的返回里都没有这个键,缺键不能把整份外观偏好判成无效。
await run('侧边聊天保留时间缺省半小时，经 API 读回并在其它偏好修改后保持', async () => {
  assert.equal(normalizeAppearancePreferences({}).sideChatRetention, '30m');
  assert.equal(normalizeAppearancePreferences({ side_chat_retention: 45 }).sideChatRetention, '30m');
  assert.equal(normalizeAppearancePreferences({ side_chat_retention: 'week' }).sideChatRetention, '30m');
  const legacy = parseAppearancePreferences({ theme: 'dark', color_theme: 'orange', font_size: 'small' });
  assert.equal(legacy.theme, 'dark');
  assert.equal(legacy.sideChatRetention, '30m');

  const saves = [];
  const applied = [];
  const controller = createAppearancePersistenceController({
    initial: {}, apply: (value) => applied.push(value.sideChatRetention),
    save: async (value) => { saves.push(value); return value; },
  });
  assert.equal(controller.restore({ theme: 'system', color_theme: 'blue', font_size: 'medium', side_chat_retention: 'forever' }), true);
  assert.equal(applied.at(-1), 'forever');
  await controller.change({ fontSize: 'large' });
  assert.equal(saves[0].side_chat_retention, 'forever');
  await controller.change({ sideChatRetention: '1d' });
  assert.equal(saves.at(-1).side_chat_retention, '1d');
  assert.equal(saves.at(-1).font_size, 'large');
  assert.equal(applied.at(-1), '1d');
});

// 场景:代码块 / 文件预览右上角手动切换代码明暗(lib/codeTheme.js),结果和主题一样存在 daemon 的
// web_ui.code_theme 里,桌面版每个工作区端口不同、本地存储留不住。
// 期望:缺省与不认识的值都按 auto(跟随主题);light / dark 经启动注入、接口返回能读到,改字号等
// 其它外观设置时随整份快照原样发给 daemon;旧 daemon 的返回里没有这个键时按 auto,不能把整份
// 外观偏好判成无效。
await run('代码明暗缺省跟随主题，手动值经启动注入、API、其它偏好修改后保持', async () => {
  assert.equal(normalizeAppearancePreferences({}).codeTheme, 'auto');
  assert.equal(normalizeAppearancePreferences({ code_theme: 'sepia' }).codeTheme, 'auto');
  assert.equal(normalizeAppearancePreferences({ codeTheme: 'dark' }).codeTheme, 'dark');
  const canonical = { theme: 'light', color_theme: 'blue', font_size: 'medium', code_theme: 'dark' };
  assert.equal(initialAppearancePreferences({ __ACECODE_APPEARANCE__: canonical }).codeTheme, 'dark');
  assert.equal(parseAppearancePreferences(canonical).codeTheme, 'dark');
  assert.equal(parseAppearancePreferences({ theme: 'dark', color_theme: 'orange', font_size: 'small' }).codeTheme, 'auto');

  const saves = [];
  const applied = [];
  const controller = createAppearancePersistenceController({
    initial: {}, apply: (value) => applied.push(value.codeTheme),
    save: async (value) => { saves.push(value); return value; },
  });
  assert.equal(controller.restore(canonical), true);
  await controller.change({ fontSize: 'large' });
  assert.equal(saves[0].code_theme, 'dark');
  const switching = controller.change({ codeTheme: 'light' });
  assert.equal(applied.at(-1), 'light');
  await switching;
  assert.equal(saves.at(-1).code_theme, 'light');
  assert.equal(saves.at(-1).font_size, 'large');
});

// 场景:用户把代码切成深色后又去换了主题(界面明暗、配色主题、主题变体任一项)。
// 期望:手动的代码明暗作废,回到 auto 跟随新主题;同一次修改里显式带了代码明暗就以它为准;
// 只改字号这类无关设置、或「换」成当前已经是的主题,都不清掉手动值。
await run('换主题时手动代码明暗回到跟随，无关修改与同值修改保留', async () => {
  const base = { theme: 'light', colorTheme: 'blue', fontSize: 'medium', themeVariant: '', codeTheme: 'dark' };
  const after = async (patch) => {
    const controller = createAppearancePersistenceController({
      initial: base, apply: () => {}, save: async (value) => value,
    });
    await controller.change(patch);
    return controller.current().codeTheme;
  };
  assert.equal(await after({ theme: 'dark' }), 'auto');
  assert.equal(await after({ theme: 'system' }), 'auto');
  assert.equal(await after({ colorTheme: 'orange' }), 'auto');
  assert.equal(await after({ themeVariant: 'night' }), 'auto');
  assert.equal(await after({ theme: 'dark', codeTheme: 'light' }), 'light');
  assert.equal(await after({ fontSize: 'large' }), 'dark');
  assert.equal(await after({ theme: 'light', colorTheme: 'blue' }), 'dark');
});
