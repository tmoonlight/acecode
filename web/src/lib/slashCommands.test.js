// SlashDropdown 排序与首段解析的纯函数测试。
//
// 覆盖 design.md D4 的加权规则与首段 chip 解析:
//   - 空查询保留 flatten 原顺序(builtin 先,skill 字典序)
//   - name 前缀 > name 子串 > desc 子串
//   - 完全不匹配过滤
//   - case-insensitive
//   - parseLeadingCommand:命中 / 未命中(命令名未知)/ 含空格 / 空串

import assert from 'node:assert/strict';
import { applyLocalePreference } from '../i18n/index.js';
import {
  rankCommands,
  commandQueryAtCursor,
  flattenCommands,
  commandsWithFallback,
  fallbackCommands,
  groupSlashCommands,
  slashCommandGroupLabel,
  slashCommandsBelowViewport,
  parseLeadingCommand,
  deleteLeadingCommandBlock,
  moveAcrossLeadingCommandBlock,
  normalizeLeadingCommandSelection,
  parseExecutableBuiltinCommand,
  resolveLeadingSlashCommand,
  slashCommandKindPresentation,
  slashCommandMatchedAlias,
} from './slashCommands.js';

function run(name, fn) {
  try {
    fn();
    console.log(`[pass] ${name}`);
  } catch (error) {
    console.error(`[fail] ${name}`);
    throw error;
  }
}

async function runAsync(name, fn) {
  try {
    await fn();
    console.log(`[pass] ${name}`);
  } catch (error) {
    console.error(`[fail] ${name}`);
    throw error;
  }
}

const ITEMS = flattenCommands({
  builtins: [
    { name: 'init', description: 'Generate AGENTS.md' },
    { name: 'compact', description: 'Compress conversation history' },
    { name: 'goal', description: 'Manage thread goal' },
    { name: 'plan', description: 'Enter plan mode' },
  ],
  skills: [
    { name: 'code-review', description: 'Review code changes' },
    { name: 'frontend-design', description: 'Design UI components' },
    { name: 'init-helper', description: 'Help with init scaffolding' },
  ],
});

run('flattenCommands 注入 kind 字段并保留 builtin/skill 顺序', () => {
  assert.equal(ITEMS.length, 7);
  assert.equal(ITEMS[0].kind, 'builtin');
  assert.equal(ITEMS[0].name, 'init');
  assert.equal(ITEMS[1].kind, 'builtin');
  assert.equal(ITEMS[2].kind, 'builtin');
  assert.equal(ITEMS[2].name, 'goal');
  assert.equal(ITEMS[3].kind, 'builtin');
  assert.equal(ITEMS[3].name, 'plan');
  assert.equal(ITEMS[4].kind, 'skill');
  assert.equal(ITEMS[4].name, 'code-review');
});

run('fallbackCommands 返回基础 builtin 命令', () => {
  const r = fallbackCommands();
  assert.equal(r.length, 11);
  assert.ok(r.every((x) => x.kind === 'builtin'));
  assert.deepEqual(r.map((x) => x.name), [
    'init', 'compact', 'feedback', 'goal', 'plan', 'turn', 'btw', 'lsp', 'sandbox', 'memory', 'advisor',
  ]);
});

run('slashCommandKindPresentation 只返回 glyph 与 label,颜色由 UI 统一处理', () => {
  const builtin = slashCommandKindPresentation({ kind: 'builtin' });
  const command = slashCommandKindPresentation({ kind: 'command' });
  const skill = slashCommandKindPresentation({ kind: 'skill' });
  const fallback = slashCommandKindPresentation({});
  assert.deepEqual(builtin, {
    icon: 'tool',
    label: '内置工具',
  });
  assert.deepEqual(command, {
    icon: 'command',
    label: '命令',
  });
  assert.deepEqual(skill, {
    icon: 'lightbulb',
    label: '技能',
  });
  assert.deepEqual(fallback, {
    icon: 'lightbulb',
    label: '技能',
  });
  assert.equal(Object.hasOwn(builtin, 'color'), false);
  assert.equal(Object.hasOwn(command, 'color'), false);
  assert.equal(Object.hasOwn(skill, 'className'), false);
});

run('flattenCommands 把 opencode commands 放在 builtin 和 skill 之间', () => {
  const items = flattenCommands({
    builtins: [{ name: 'init', description: 'Generate AGENTS.md' }],
    commands: [{ name: 'opsx-apply', description: 'Apply OpenSpec change' }],
    skills: [{ name: 'openspec-apply-change', description: 'Apply change skill' }],
  });
  assert.deepEqual(items.map((x) => `${x.kind}:${x.name}`), [
    'builtin:init',
    'command:opsx-apply',
    'skill:openspec-apply-change',
  ]);
});

run('commandsWithFallback:空响应回退到基础命令', () => {
  const r1 = commandsWithFallback(null);
  const r2 = commandsWithFallback({ builtins: [], skills: [] });
  const expected = [
    'init', 'compact', 'feedback', 'goal', 'plan', 'turn', 'btw', 'lsp', 'sandbox', 'memory', 'advisor',
  ];
  assert.deepEqual(r1.map((x) => x.name), expected);
  assert.deepEqual(r2.map((x) => x.name), expected);
});

run('commandsWithFallback:后端返回 skills 时保留 skill + builtin 组合', () => {
  const r = commandsWithFallback({
    builtins: [
      { name: 'init', description: 'Generate AGENTS.md' },
      { name: 'compact', description: 'Compress conversation history' },
      { name: 'goal', description: 'Manage thread goal' },
      { name: 'plan', description: 'Enter plan mode' },
    ],
    skills: [{ name: 'calculator', description: 'Exact math' }],
  });
  assert.deepEqual(r.map((x) => `${x.kind}:${x.name}`), [
    'builtin:init',
    'builtin:compact',
    'builtin:feedback',
    'builtin:goal',
    'builtin:plan',
    'builtin:turn',
    'builtin:btw',
    'builtin:lsp',
    'builtin:sandbox',
    'builtin:memory',
    'builtin:advisor',
    'skill:calculator',
  ]);
});

run('commandsWithFallback:保留 command kind 并放在基础 builtin 后', () => {
  const r = commandsWithFallback({
    commands: [{ name: 'opsx-apply', description: 'Apply OpenSpec change' }],
    skills: [{ name: 'calculator', description: 'Exact math' }],
  });
  assert.deepEqual(r.map((x) => `${x.kind}:${x.name}`), [
    'builtin:init',
    'builtin:compact',
    'builtin:feedback',
    'builtin:goal',
    'builtin:plan',
    'builtin:turn',
    'builtin:btw',
    'builtin:lsp',
    'builtin:sandbox',
    'builtin:memory',
    'builtin:advisor',
    'command:opsx-apply',
    'skill:calculator',
  ]);
});

run('commandsWithFallback:skills-only 响应也补上基础命令', () => {
  const r = commandsWithFallback({
    skills: [{ name: 'calculator', description: 'Exact math' }],
  });
  assert.deepEqual(r.map((x) => `${x.kind}:${x.name}`), [
    'builtin:init',
    'builtin:compact',
    'builtin:feedback',
    'builtin:goal',
    'builtin:plan',
    'builtin:turn',
    'builtin:btw',
    'builtin:lsp',
    'builtin:sandbox',
    'builtin:memory',
    'builtin:advisor',
    'skill:calculator',
  ]);
});

run('commandsWithFallback:partial builtin 响应补齐缺失基础命令', () => {
  const r = commandsWithFallback({
    builtins: [{ name: 'init', description: 'custom init' }],
    skills: [{ name: 'calculator', description: 'Exact math' }],
  });
  assert.deepEqual(r.map((x) => `${x.kind}:${x.name}`), [
    'builtin:init',
    'builtin:compact',
    'builtin:feedback',
    'builtin:goal',
    'builtin:plan',
    'builtin:turn',
    'builtin:btw',
    'builtin:lsp',
    'builtin:sandbox',
    'builtin:memory',
    'builtin:advisor',
    'skill:calculator',
  ]);
  assert.equal(r[0].description, '分析此代码库并生成（或改进）AGENTS.md');
});

run('commandsWithFallback:额外 builtin 保留在基础命令之后', () => {
  const r = commandsWithFallback({
    builtins: [
      { name: 'init', description: 'custom init' },
      { name: 'custom', description: 'Custom command' },
    ],
  });
  assert.deepEqual(r.map((x) => `${x.kind}:${x.name}`), [
    'builtin:init',
    'builtin:compact',
    'builtin:feedback',
    'builtin:goal',
    'builtin:plan',
    'builtin:turn',
    'builtin:btw',
    'builtin:lsp',
    'builtin:sandbox',
    'builtin:memory',
    'builtin:advisor',
    'builtin:custom',
  ]);
});

run('空查询返回原 flatten 顺序(builtin 在前)', () => {
  const r = rankCommands('', ITEMS);
  assert.equal(r.length, 7);
  assert.equal(r[0].name, 'init');
  assert.equal(r[1].name, 'compact');
  assert.equal(r[2].name, 'goal');
  assert.equal(r[3].name, 'plan');
  assert.equal(r[4].name, 'code-review');
});

run('name 前缀匹配 > name 子串 > description 子串', () => {
  // "init" 命中:init(前缀+1000)、init-helper(前缀+1000)、code-review(无)、
  // frontend-design(无),compact(无)
  // 同分按字典序:"init" < "init-helper"
  const r = rankCommands('init', ITEMS);
  assert.equal(r.length, 2);
  assert.equal(r[0].name, 'init');
  assert.equal(r[1].name, 'init-helper');
});

run('description 子串匹配在 name 不命中时仍然被收录', () => {
  // “历史”只在 compact 的本地化 description 里出现 → 该项分数 100
  const r = rankCommands('历史', ITEMS);
  assert.equal(r.length, 1);
  assert.equal(r[0].name, 'compact');
});

run('不区分大小写', () => {
  const r = rankCommands('INIT', ITEMS);
  assert.equal(r.length, 2);
  assert.equal(r[0].name, 'init');
});

run('完全不匹配过滤', () => {
  const r = rankCommands('xyz123', ITEMS);
  assert.equal(r.length, 0);
});

run('name 子串非前缀的命中', () => {
  // "review" 不是任何 name 的前缀,但是 code-review 包含子串 → 分数 500
  const r = rankCommands('review', ITEMS);
  assert.equal(r.length, 1);
  assert.equal(r[0].name, 'code-review');
});

run('parseLeadingCommand:已知命令名命中', () => {
  const r = parseLeadingCommand('/init 看一下', ['init', 'compact']);
  assert.equal(r.name, 'init');
  assert.equal(r.headLength, 5); // "/init"
});

run('parseLeadingCommand:首段是未知名 → name null,但 headLength 仍计算', () => {
  const r = parseLeadingCommand('/foobar test', ['init']);
  assert.equal(r.name, null);
  assert.equal(r.headLength, 7); // "/foobar"
});

run('parseLeadingCommand:无空格的纯首段', () => {
  const r = parseLeadingCommand('/init', ['init']);
  assert.equal(r.name, 'init');
  assert.equal(r.headLength, 5);
});

run('parseLeadingCommand:不以 / 开头返回 null + headLength=0', () => {
  const r = parseLeadingCommand('hello', ['init']);
  assert.equal(r.name, null);
  assert.equal(r.headLength, 0);
});

run('parseLeadingCommand:空串安全', () => {
  const r = parseLeadingCommand('', ['init']);
  assert.equal(r.name, null);
  assert.equal(r.headLength, 0);
});

run('parseLeadingCommand:tab 与换行也算空白边界', () => {
  const r1 = parseLeadingCommand('/init\thello', ['init']);
  assert.equal(r1.name, 'init');
  assert.equal(r1.headLength, 5);
  const r2 = parseLeadingCommand('/init\nnext', ['init']);
  assert.equal(r2.name, 'init');
  assert.equal(r2.headLength, 5);
});

run('deleteLeadingCommandBlock:Backspace 在命令块内会整块删除', () => {
  const text = '/init hello';
  const leading = parseLeadingCommand(text, ['init']);
  assert.deepEqual(deleteLeadingCommandBlock(text, leading, 3, 3, 'backward'), {
    value: 'hello',
    selectionStart: 0,
    selectionEnd: 0,
  });
});

run('deleteLeadingCommandBlock:Backspace 在命令后的空格处也整块删除', () => {
  const text = '/init hello';
  const leading = parseLeadingCommand(text, ['init']);
  assert.equal(deleteLeadingCommandBlock(text, leading, 6, 6, 'backward')?.value, 'hello');
});

run('deleteLeadingCommandBlock:Delete 在命令块前会整块删除', () => {
  const text = '/compact now';
  const leading = parseLeadingCommand(text, ['compact']);
  assert.equal(deleteLeadingCommandBlock(text, leading, 0, 0, 'forward')?.value, 'now');
});

run('deleteLeadingCommandBlock:选区碰到命令块时删除整个命令和选区', () => {
  const text = '/init hello world';
  const leading = parseLeadingCommand(text, ['init']);
  assert.equal(deleteLeadingCommandBlock(text, leading, 2, 11, 'backward')?.value, 'world');
});

run('deleteLeadingCommandBlock:不碰到命令块时返回 null', () => {
  const text = '/init hello';
  const leading = parseLeadingCommand(text, ['init']);
  assert.equal(deleteLeadingCommandBlock(text, leading, 7, 7, 'backward'), null);
  assert.equal(deleteLeadingCommandBlock('plain', { name: null, headLength: 0 }, 1, 1, 'backward'), null);
});

run('normalizeLeadingCommandSelection:光标落在命令块内部时归到块后', () => {
  const text = '/init hello';
  const leading = parseLeadingCommand(text, ['init']);
  assert.deepEqual(normalizeLeadingCommandSelection(text, leading, 3, 3), {
    selectionStart: 6,
    selectionEnd: 6,
  });
  assert.equal(normalizeLeadingCommandSelection(text, leading, 0, 0), null);
  assert.equal(normalizeLeadingCommandSelection(text, leading, 6, 6), null);
  assert.equal(normalizeLeadingCommandSelection(text, leading, 7, 7), null);
});

run('normalizeLeadingCommandSelection:选区碰到命令块内部时扩成整块', () => {
  const text = '/init hello world';
  const leading = parseLeadingCommand(text, ['init']);
  assert.deepEqual(normalizeLeadingCommandSelection(text, leading, 0, 3), {
    selectionStart: 0,
    selectionEnd: 6,
  });
  assert.deepEqual(normalizeLeadingCommandSelection(text, leading, 3, 11), {
    selectionStart: 0,
    selectionEnd: 11,
  });
  assert.equal(normalizeLeadingCommandSelection(text, leading, 6, 11), null);
});

run('moveAcrossLeadingCommandBlock:左右方向键一次跨过命令块', () => {
  const text = '/init hello';
  const leading = parseLeadingCommand(text, ['init']);
  assert.deepEqual(moveAcrossLeadingCommandBlock(text, leading, 6, 6, 'backward'), {
    selectionStart: 0,
    selectionEnd: 0,
  });
  assert.deepEqual(moveAcrossLeadingCommandBlock(text, leading, 0, 0, 'forward'), {
    selectionStart: 6,
    selectionEnd: 6,
  });
  assert.equal(moveAcrossLeadingCommandBlock(text, leading, 7, 7, 'backward'), null);
  assert.equal(moveAcrossLeadingCommandBlock(text, leading, 0, 6, 'forward'), null);
});

// resolveLeadingSlashCommand:transcript 用户气泡把首段命令渲染成徽标的解析层。
// 触发场景:用户发送 "/<skill> 参数",UI 要把 "/skill" 切出来高亮 + 取描述做 hover。
run('resolveLeadingSlashCommand:命中 skill,切出 token/rest 并带回 kind 与描述', () => {
  const r = resolveLeadingSlashCommand('/code-review 看看第三个改动', ITEMS);
  assert.equal(r.token, '/code-review');
  assert.equal(r.name, 'code-review');
  assert.equal(r.kind, 'skill');
  assert.equal(r.description, 'Review code changes');
  // rest 保留分隔空白,交给 whitespace-pre-wrap 还原视觉间距
  assert.equal(r.rest, ' 看看第三个改动');
});

run('resolveLeadingSlashCommand:命中 builtin 也返回 builtin kind', () => {
  const r = resolveLeadingSlashCommand('/init', ITEMS);
  assert.equal(r.name, 'init');
  assert.equal(r.kind, 'builtin');
  assert.equal(r.token, '/init');
  assert.equal(r.rest, '');
});

run('resolveLeadingSlashCommand:命中 opencode command 返回 command kind', () => {
  const items = flattenCommands({
    commands: [{ name: 'opsx-apply', description: 'Apply OpenSpec change' }],
  });
  const r = resolveLeadingSlashCommand('/opsx-apply change-123', items);
  assert.equal(r.name, 'opsx-apply');
  assert.equal(r.kind, 'command');
  assert.equal(r.token, '/opsx-apply');
  assert.equal(slashCommandKindPresentation(r).icon, 'command');
});

run('resolveLeadingSlashCommand:输入框 chip 可从首段命令取回对应 glyph', () => {
  assert.equal(slashCommandKindPresentation({ kind: 'builtin', name: 'goal' }).icon, 'Goal');
  const selectedBuiltin = resolveLeadingSlashCommand('/init ', ITEMS);
  const typedSkill = resolveLeadingSlashCommand('/code-review 看看第三个改动', ITEMS);
  assert.equal(slashCommandKindPresentation(selectedBuiltin).icon, 'tool');
  assert.equal(selectedBuiltin.token, '/init');
  assert.equal(selectedBuiltin.rest, ' ');
  assert.equal(slashCommandKindPresentation(typedSkill).icon, 'lightbulb');
  assert.equal(typedSkill.token, '/code-review');
  assert.equal(typedSkill.rest, ' 看看第三个改动');
});

// 期望行为:未命中 skill(命令名未知)必须返回 null,UI 据此回退纯文本,
// 不能把 /foobar 误高亮成命令。这是本次美化的核心边界。
run('resolveLeadingSlashCommand:未知命令名返回 null(未命中 skill)', () => {
  assert.equal(resolveLeadingSlashCommand('/foobar test', ITEMS), null);
});

run('resolveLeadingSlashCommand:不以 / 开头 / 空串 / 空清单均返回 null', () => {
  assert.equal(resolveLeadingSlashCommand('看看第三个球衣', ITEMS), null);
  assert.equal(resolveLeadingSlashCommand('', ITEMS), null);
  // 命令清单还没加载完(空数组)时,任何命令都视为未命中,回退纯文本
  assert.equal(resolveLeadingSlashCommand('/init', []), null);
});

run('resolveLeadingSlashCommand:命中但该命令无描述时 description 为空串', () => {
  const items = flattenCommands({ skills: [{ name: 'nodesc' }] });
  const r = resolveLeadingSlashCommand('/nodesc 干活', items);
  assert.equal(r.name, 'nodesc');
  assert.equal(r.description, '');
});

run('parseExecutableBuiltinCommand:识别 init、compact、goal 和 plan', () => {
  assert.deepEqual(parseExecutableBuiltinCommand('/init'), {
    name: 'init',
    args: '',
    display_text: '/init',
  });
  assert.deepEqual(parseExecutableBuiltinCommand('/compact now'), {
    name: 'compact',
    args: 'now',
    display_text: '/compact now',
  });
  assert.deepEqual(parseExecutableBuiltinCommand('/goal --tokens 50K finish'), {
    name: 'goal',
    args: '--tokens 50K finish',
    display_text: '/goal --tokens 50K finish',
  });
  assert.deepEqual(parseExecutableBuiltinCommand('/plan inspect first'), {
    name: 'plan',
    args: 'inspect first',
    display_text: '/plan inspect first',
  });
  assert.equal(parseExecutableBuiltinCommand('/code-review check this'), null);
  assert.equal(parseExecutableBuiltinCommand('/feedback details'), null);
  assert.equal(parseExecutableBuiltinCommand('/unknown'), null);
  assert.equal(parseExecutableBuiltinCommand('plain text'), null);
});

// 场景:三名命令 generate(别名 new、create),用户分别敲 "new" / "create" / "gen" / 空查询。
// 期望:generate 只出一行;敲 new 显示 "generate (new)",敲 create 显示
// "generate (create)";原名命中或空查询不标别名。
run('slashCommandMatchedAlias:只标出用户敲中的那个别名', () => {
  const items = [
    { kind: 'command', name: 'generate', description: 'Generate a scaffold', aliases: ['new', 'create'] },
    { kind: 'command', name: 'help', description: 'Show help' },
  ];
  const byNew = rankCommands('new', items);
  assert.deepEqual(byNew.map((x) => x.name), ['generate']);
  assert.equal(slashCommandMatchedAlias(byNew[0], 'new'), 'new');
  const byCreate = rankCommands('create', items);
  assert.deepEqual(byCreate.map((x) => x.name), ['generate']);
  assert.equal(slashCommandMatchedAlias(byCreate[0], 'create'), 'create');
  assert.equal(slashCommandMatchedAlias(items[0], 'gen'), '');
  assert.equal(slashCommandMatchedAlias(items[0], ''), '');
  assert.equal(slashCommandMatchedAlias(items[1], 'help'), '');
});

// 场景:/btw 的别名 side。
// 期望:fallback 清单只有 btw 一条且带 aliases:['side'];敲 side 时 btw 排第一并标出别名。
run('fallbackCommands:side 作为 btw 的别名,不单列一条', () => {
  const btw = fallbackCommands().find((x) => x.name === 'btw');
  assert.deepEqual(btw.aliases, ['side']);
  const ranked = rankCommands('side', fallbackCommands());
  assert.equal(ranked[0].name, 'btw');
  assert.equal(slashCommandMatchedAlias(ranked[0], 'side'), 'side');
});

// 场景:新 daemon 在 builtin 上带 aliases;旧 daemon 把别名 side 单列一条 builtin。
// 期望:两种响应都只得到一条 btw(aliases 含 side),旧响应里单列的 side 被丢弃。
run('flattenCommands:合并后端 aliases,并丢弃旧响应里单列的别名条目', () => {
  const fresh = commandsWithFallback({
    builtins: [{ name: 'btw', description: 'x', aliases: ['side'] }],
  });
  const legacy = commandsWithFallback({
    builtins: [
      { name: 'side', description: 'Alias for /btw' },
      { name: 'btw', description: 'x' },
    ],
  });
  for (const list of [fresh, legacy]) {
    assert.equal(list.filter((x) => x.name === 'side').length, 0);
    const btw = list.filter((x) => x.name === 'btw');
    assert.equal(btw.length, 1);
    assert.deepEqual(btw[0].aliases, ['side']);
  }
});

// 场景:会话转写里已发送的 "/side 问题" 与 "/btw 问题"。
// 期望:别名与原名都渲染成 builtin chip,别名命中时描述取原名那条。
run('resolveLeadingSlashCommand:别名与原名都渲染成 builtin chip', () => {
  const list = commandsWithFallback(null);
  const side = resolveLeadingSlashCommand('/side what changed?', list);
  assert.equal(side.name, 'side');
  assert.equal(side.kind, 'builtin');
  assert.equal(side.token, '/side');
  assert.equal(side.rest, ' what changed?');
  const full = resolveLeadingSlashCommand('/btw what changed?', list);
  assert.equal(full.name, 'btw');
  assert.equal(full.kind, 'builtin');
  assert.equal(full.token, '/btw');
  assert.equal(side.description, full.description);
});

// 场景:远程控制(/rc、/remote-control)已整体移除。
// 期望:两者都不再进 builtin command HTTP 面白名单,按普通消息发送。
run('parseExecutableBuiltinCommand:已移除的 rc 与 remote-control 不再可执行', () => {
  assert.equal(parseExecutableBuiltinCommand('/rc'), null);
  assert.equal(parseExecutableBuiltinCommand('/rc off'), null);
  assert.equal(parseExecutableBuiltinCommand('/remote-control show'), null);
});

await runAsync('已知 builtin 元数据随语言切换，未知后端文案保持原样', async () => {
  try {
    await applyLocalePreference('en-US', { cache: false, effectiveLocale: 'en-US' });
    const items = flattenCommands({
      builtins: [
        { name: 'init', description: '后端自定义 init 文案' },
        { name: 'custom', description: '用户自定义命令说明' },
      ],
    });
    assert.equal(items[0].description, 'Analyze this codebase and generate (or improve) AGENTS.md');
    assert.equal(items[1].description, '用户自定义命令说明');
    assert.equal(slashCommandKindPresentation(items[0]).label, 'Built-in tool');
  } finally {
    await applyLocalePreference('zh-CN', { cache: false, effectiveLocale: 'zh-CN' });
  }
});

run('skill queries follow the caret in prose while builtin commands remain leading-only', () => {
  assert.deepEqual(commandQueryAtCursor('Please /rev then continue', 11), {
    begin: 7, end: 11, query: 'rev', leading: false, trigger: '/',
  });
  assert.equal(commandQueryAtCursor('/compact ', 8).leading, true);
  assert.equal(commandQueryAtCursor('Use $review ', 11).leading, false);
  assert.equal(commandQueryAtCursor('src/path', 8), null);
  assert.equal(commandQueryAtCursor('plain text ', 11), null);
});

run('skill command catalog retains canonical explicit mention identity', () => {
  const commands = flattenCommands({ skills: [{ name: 'review', path: '/skills/review/SKILL.md', mention: '$review' }] });
  assert.equal(commands[0].path, '/skills/review/SKILL.md');
  assert.equal(commands[0].mention, '$review');
});

run('Chinese prose and punctuation bound inline skill queries without consuming following prose', () => {
  assert.deepEqual(commandQueryAtCursor('请用/rev检查这个文件', 6), {
    begin: 2, end: 6, query: 'rev', leading: false, trigger: '/',
  });
  assert.equal(commandQueryAtCursor('使用（$review）', 10).end, 10);
  assert.equal(commandQueryAtCursor('请用/review检查', 6).end, 9);
  for (const text of ['https://host/review', 'src/review', 'C:/review', 'foo$review']) {
    assert.equal(commandQueryAtCursor(text, text.length), null);
  }
});

run('advisor keeps multiword saved names together and supports off', () => {
  assert.equal(parseExecutableBuiltinCommand('/advisor').args, '');
  assert.equal(parseExecutableBuiltinCommand('/advisor --full My model').args, '--full My model');
  assert.equal(parseExecutableBuiltinCommand('/advisor off').name, 'advisor');
  assert.equal(parseExecutableBuiltinCommand('/advisor-test'), null);
});
// ---- 斜杠菜单分组(用户反馈:希望优先看到项目技能)----

const GROUPED_ITEMS = commandsWithFallback({
  builtins: [{ name: 'compact', description: 'Compress conversation history' }],
  commands: [{ name: 'opsx-apply', description: 'Apply OpenSpec change' }],
  skills: [
    { name: 'alpha-global', description: 'global skill' },
    { name: 'deploy-app', description: 'Deploy this project', source: 'project' },
    { name: 'release-notes', description: 'Write notes before compacting', source: 'project' },
    { name: 'zeta-global', description: 'another global skill', source: 'global' },
  ],
});

function groupShape(result) {
  return result.groups.map((g) => `${g.key}:${g.items.map((it) => it.name).join(',')}`);
}

// 场景:空查询打开菜单。期望:项目技能整组排在内置命令之前,全局技能在最后;
// 拍平后的 items 与分组顺序一致(键盘上下、回车按它走)。
// 回归:改动前第一屏 8 行全是内置命令,项目技能要往下翻才看得到。
run('空查询:项目技能 → 命令 → 全局技能', () => {
  const r = groupSlashCommands('', GROUPED_ITEMS);
  assert.deepEqual(r.groups.map((g) => g.key), ['projectSkills', 'commands', 'globalSkills']);
  assert.deepEqual(r.groups[0].items.map((it) => it.name), ['deploy-app', 'release-notes']);
  assert.equal(r.groups[1].items[0].name, 'init');
  assert.equal(r.groups[1].items.at(-1).name, 'opsx-apply');
  assert.deepEqual(r.groups[2].items.map((it) => it.name), ['alpha-global', 'zeta-global']);
  assert.deepEqual(r.items, r.groups.flatMap((g) => g.items));
  assert.equal(r.items.length, GROUPED_ITEMS.length);
});

// 场景:敲 /comp。compact 是名字开头匹配,release-notes 只是描述里带 compacting。
// 期望:命令组排在项目技能组前面,回车(items[0])仍选中 compact。
// 回归:如果组顺序固定不变,回车会选中项目技能,只用键盘的用户会被抢走命令。
run('有查询词:组的先后按组内最好的匹配档位,回车仍是最佳匹配', () => {
  const r = groupSlashCommands('comp', GROUPED_ITEMS);
  assert.deepEqual(groupShape(r), ['commands:compact', 'projectSkills:release-notes']);
  assert.equal(r.items[0].name, 'compact');
});

// 场景:项目技能与全局技能同为名字开头匹配(同一档)。期望:项目技能组在前。
run('有查询词且同档:项目技能组在前', () => {
  const items = flattenCommands({
    skills: [
      { name: 'deploy-global', description: '' },
      { name: 'deploy-app', description: '', source: 'project' },
    ],
  });
  const r = groupSlashCommands('deploy', items);
  assert.deepEqual(groupShape(r), ['projectSkills:deploy-app', 'globalSkills:deploy-global']);
});

// 场景:句中敲 / 或 $ 时 InputBar 只给技能。期望:只剩两组,不出现空的命令组;
// 不带 source 的技能(旧 daemon)按全局技能处理。
run('只有技能时只出现技能组,缺 source 按全局', () => {
  const skills = GROUPED_ITEMS.filter((it) => it.kind === 'skill');
  const r = groupSlashCommands('', skills);
  assert.deepEqual(r.groups.map((g) => g.key), ['projectSkills', 'globalSkills']);
  const legacy = flattenCommands({ skills: [{ name: 'old-daemon-skill' }] });
  assert.equal(Object.hasOwn(legacy[0], 'source'), false);
  assert.deepEqual(groupSlashCommands('', legacy).groups.map((g) => g.key), ['globalSkills']);
});

// 场景:项目里有 plan-review 技能,用户完整敲出 /plan 后回车。两者名字都以 plan 开头,
// 分组规则同档时项目技能排前。期望:名字完全相同单独一档,命令组排前,回车仍是内置 plan;
// 只敲一半(/pl)时仍按同档规则项目技能在前。
// 回归:没有「完全相同」这一档时,/plan 回车会选中 plan-review。
run('完整敲出命令名时回车仍是该命令,不被同前缀的项目技能抢走', () => {
  const items = commandsWithFallback({
    skills: [{ name: 'plan-review', description: 'Review a plan', source: 'project' }],
  });
  const exact = groupSlashCommands('plan', items);
  assert.equal(exact.items[0].kind, 'builtin');
  assert.equal(exact.items[0].name, 'plan');
  assert.deepEqual(exact.groups.map((g) => g.key), ['commands', 'projectSkills']);
  const partial = groupSlashCommands('pl', items);
  assert.equal(partial.items[0].name, 'plan-review');
  // 别名完整敲出同样算完全相同:/side 回车仍是 btw。
  assert.equal(groupSlashCommands('side', items).items[0].name, 'btw');
});

// 场景:装了 plan-review 插件(一条命令 + 一条技能),另有普通命令与全局技能。
// 期望:插件的命令和技能都进「插件」组,排在命令之后、全局技能之前;带冒号但后端没标
// plugin 的命令(子目录里的自定义命令、旧 daemon)留在原来的组,不按名字猜。
run('插件带来的命令与技能单独一组', () => {
  const items = flattenCommands({
    builtins: [{ name: 'compact', description: '' }],
    commands: [
      { name: 'git:commit', description: '' },
      { name: 'plan-review:review', description: 'Review the plan', plugin: 'plan-review' },
    ],
    skills: [
      { name: 'alpha-global', description: '', source: 'global' },
      { name: 'deploy-app', description: '', source: 'project' },
      { name: 'plan-review:grilling', description: '', source: 'global', plugin: 'plan-review' },
    ],
  });
  assert.deepEqual(groupShape(groupSlashCommands('', items)), [
    'projectSkills:deploy-app',
    'commands:compact,git:commit',
    'plugins:plan-review:review,plan-review:grilling',
    'globalSkills:alpha-global',
  ]);
  // 敲 /plan-review:g 时最佳匹配在插件组,回车选中它。
  assert.equal(groupSlashCommands('plan-review:g', items).items[0].name, 'plan-review:grilling');
});

// 场景:同一个插件的命令与技能同名(demo:review)。敲出来执行的是命令。
// 期望:整份菜单只出现命令那一行;句中只给技能时(没有命令可挡)技能仍然在。
run('插件命令与技能同名时只留命令', () => {
  const items = flattenCommands({
    commands: [{ name: 'demo:review', description: 'cmd', plugin: 'demo' }],
    skills: [{ name: 'demo:review', description: 'skill', plugin: 'demo' }],
  });
  const r = groupSlashCommands('', items);
  assert.equal(r.items.length, 1);
  assert.equal(r.items[0].kind, 'command');
  const skillsOnly = groupSlashCommands('', items.filter((it) => it.kind === 'skill'));
  assert.deepEqual(groupShape(skillsOnly), ['plugins:demo:review']);
});

run('完全不匹配时没有任何组', () => {
  const r = groupSlashCommands('xyz123', GROUPED_ITEMS);
  assert.deepEqual(r.groups, []);
  assert.deepEqual(r.items, []);
});

run('组标题文案', () => {
  assert.equal(slashCommandGroupLabel('projectSkills'), '项目技能');
  assert.equal(slashCommandGroupLabel('commands'), '命令');
  assert.equal(slashCommandGroupLabel('plugins'), '插件');
  assert.equal(slashCommandGroupLabel('globalSkills'), '全局技能');
});

// 场景:底部「还有 N 条」提示。组标题高 28、命令行高 36;两组各 3 条时总高
// 28+108+28+108=272。期望:可视区下沿 200 时,第二组第 2 条(顶 200)起算在下面 → 2 条;
// 下沿正好落在某行顶部时那一行算在下面,半露的行算看得见。
run('slashCommandsBelowViewport 把组标题高度算进去', () => {
  const groups = [{ items: [1, 2, 3] }, { items: [4, 5, 6] }];
  const sizes = { rowHeight: 36, headerHeight: 28 };
  assert.equal(slashCommandsBelowViewport(groups, 200, sizes), 2);
  assert.equal(slashCommandsBelowViewport(groups, 201, sizes), 1);
  assert.equal(slashCommandsBelowViewport(groups, 272, sizes), 0);
  assert.equal(slashCommandsBelowViewport(groups, 0, sizes), 6);
  assert.equal(slashCommandsBelowViewport([], 100, sizes), 0);
});
