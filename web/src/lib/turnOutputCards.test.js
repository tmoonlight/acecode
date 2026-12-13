import assert from 'node:assert/strict';
import {
  OUTPUT_CARDS_COLLAPSED_LIMIT,
  changesWithoutOutputCards,
  collectTurnOutputCards,
  isOutputCardPath,
  mayContainOutputLink,
  outputCardTypeLabel,
  outputLinksInText,
  splitOutputCards,
} from './turnOutputCards.js';

function run(name, fn) {
  try {
    fn();
    console.log(`[pass] ${name}`);
  } catch (error) {
    console.error(`[fail] ${name}`);
    throw error;
  }
}

const CWD = 'N:\\Users\\shao\\proj';
const user = (id) => ({ kind: 'msg', role: 'user', id, messageId: `m-${id}`, content: 'q' });
const assistant = (id, content) => ({ kind: 'msg', role: 'assistant', id, content });
const tool = (id, fields) => ({ kind: 'tool', id, tool: { isDone: true, success: true, ...fields } });

run('前两轮分别生成 PPT 和 Word,第三轮追问只引用两份旧文件', () => {
  const sets = collectTurnOutputCards([
    user('u1'),
    tool('t1', { tool: 'pptx_edit', summary: { verb: 'Created', object: 'one-slide.pptx' } }),
    assistant('a1', '[打开一页 PPT](one-slide.pptx)'),
    user('u2'),
    tool('t2', { tool: 'bash', metadata: { output_files: ['rainy-walk.docx'] } }),
    assistant('a2', '[打开 Word 文档](rainy-walk.docx)'),
    user('u3'),
    assistant('a3', '[雨后散步指南](rainy-walk.docx) 里没有表格,要参考[一页 PPT](one-slide.pptx)吗?'),
  ], { cwd: CWD });
  assert.deepEqual(sets.map((s) => [s.userItemId, ...s.files.map((f) => f.name)]), [
    ['u1', 'one-slide.pptx'], ['u2', 'rainy-walk.docx'],
  ]);
});

run('仅引用未交付的文件、只读、写入失败和删除都不出卡片', () => {
  const items = [
    user('u1'),
    assistant('a1', '[示例](example.pdf)'),
    user('u2'),
    tool('t1', { tool: 'pptx_read', summary: { verb: 'Read', object: 'slides.pptx' } }),
    tool('t2', { tool: 'file_write', success: false, summary: { verb: 'Created', object: 'failed.docx' } }),
    tool('t3', { tool: 'apply_patch', metadata: { files: [{ type: 'delete', path: 'old.pdf' }] } }),
    assistant('a2', '[参考](slides.pptx) [失败](failed.docx)'),
    tool('t4', { tool: 'task_complete', metadata: { wrap_up: { recap: '[旧文件](old.pdf)' } } }),
  ];
  assert.deepEqual(collectTurnOutputCards(items, { cwd: CWD }), []);
});

run('混合交付按完整路径匹配,链接的编辑排在未链接的新文件前', () => {
  const sets = collectTurnOutputCards([
    user('u1'),
    tool('t1', { tool: 'bash', metadata: { output_files: ['out/new.xlsx'] } }),
    tool('t2', { tool: 'pptx_edit', summary: { verb: 'Edited', object: 'N:/Users/shao/proj/out/Deck.pptx' } }),
    tool('t3', { tool: 'apply_patch', metadata: { files: [{ type: 'update', path: 'out/v2.pdf' }] } }),
    assistant('a1', '[原稿](in/deck.pptx) 和 [新版](out/deck.pptx)'),
    tool('t4', { tool: 'task_complete', metadata: { wrap_up: { recap: '[参考](old.docx) [新版](out/v2.pdf)' } } }),
  ], { cwd: CWD });
  assert.deepEqual(sets[0].files.map((f) => f.name), ['deck.pptx', 'v2.pdf', 'new.xlsx']);
});

run('本轮写出并链接的 pptx 画卡片,txt 不画', () => {
  // 场景:用户截图里的对比 —— 同样写成 Markdown 链接,PPT 有卡片、TXT 只有正文链接。
  // 期望:只收 pptx;路径按工作目录还原成绝对路径,卡片标题是文件名、副标题是 PowerPoint。
  const sets = collectTurnOutputCards([
    user('u1'),
    tool('t1', { tool: 'bash', metadata: { output_files: ['散步时,找个圆.pptx', 'notes.txt'] } }),
    assistant('a1', '共 4 页:[散步时,找个圆.pptx](散步时,找个圆.pptx)\n\n另有 [notes.txt](notes.txt)'),
  ], { cwd: CWD });
  assert.equal(sets.length, 1);
  assert.equal(sets[0].userItemId, 'u1');
  assert.deepEqual(sets[0].files.map((f) => [f.path, f.name, f.typeLabel]), [
    ['N:\\Users\\shao\\proj\\散步时,找个圆.pptx', '散步时,找个圆.pptx', 'PowerPoint'],
  ]);
});

run('代码块、行内代码、图片里的路径不算链接', () => {
  // 场景:模型在代码块里举例 `[a](report.pdf)`,或只用反引号写了路径。
  // 期望:没有可用于排序或匹配编辑的链接。
  const text = [
    '```md',
    '[x](a.pdf)',
    '```',
    '`[y](b.pdf)` 和 `c.docx`',
    '![img](d.pdf)',
  ].join('\n');
  assert.deepEqual(outputLinksInText(text), []);
});

run('中文文件名的百分号编码与盘符路径能还原', () => {
  // 场景:markdown-it 会把中文和反斜杠编码成 %E6.. / %5C,旧问题里这类链接点不开。
  // 期望:卡片拿到解码后的真实路径。
  const sets = collectTurnOutputCards([
    user('u1'),
    tool('t1', { tool: 'file_edit', summary: { verb: 'Edited', object: 'N:/Users/shao/Desktop/季度报告.docx' } }),
    assistant('a1', '[报告](<N:\\Users\\shao\\Desktop\\季度报告.docx>)'),
  ], { cwd: CWD });
  assert.equal(sets[0].files[0].path, 'N:\\Users\\shao\\Desktop\\季度报告.docx');
  assert.equal(sets[0].files[0].typeLabel, 'Word');
});

run('task_complete 完成总结能链接本轮编辑的文件', () => {
  // 场景:ACECode 的回合多以 task_complete 收尾,文件链接只写在 wrap_up.recap 里,
  // 原始条目里它是工具行而不是助手正文。期望:照样出卡片。
  const sets = collectTurnOutputCards([
    user('u1'),
    tool('t0', { tool: 'pptx_edit', summary: { verb: 'Edited', object: 'out/deck.pptx' } }),
    tool('t1', { tool: 'task_complete', metadata: { wrap_up: { recap: '已生成 [deck](out/deck.pptx)' } } }),
  ], { cwd: CWD });
  assert.deepEqual(sets[0].files.map((f) => f.path), ['N:\\Users\\shao\\proj\\out\\deck.pptx']);
});

run('工具证据:bash 探测产物、新建文件、apply_patch 新增', () => {
  // 场景:脚本生成 PDF(bash 的 metadata.output_files)、幻灯片工具新建(摘要 Created)、
  // apply_patch 新增 docx 路径;模型回复里一个链接都没写。
  // 期望:三处都出卡片,按出现顺序;编辑已有文件(Edited)不算。
  const items = [
    user('u1'),
    tool('t1', { tool: 'bash', metadata: { output_files: ['N:\\Users\\shao\\proj\\build\\r.pdf'] } }),
    tool('t2', { tool: 'pptx_edit', summary: { verb: 'Created', object: 'slides/a.pptx' } }),
    tool('t3', { tool: 'apply_patch', metadata: { files: [{ type: 'add', path: 'doc/new.docx' }, { type: 'update', path: 'doc/old.docx' }] } }),
    tool('t4', { tool: 'pptx_edit', summary: { verb: 'Edited', object: 'slides/b.pptx' } }),
  ];
  const sets = collectTurnOutputCards(items, { cwd: CWD });
  assert.deepEqual(sets[0].files.map((f) => f.name), ['r.pdf', 'a.pptx', 'new.docx']);
});

run('失败的工具不算新建,但 bash 失败时探测到的产物仍算', () => {
  // 场景:file_write 失败但摘要里仍带 Created;bash 退出码非 0 但脚本已经写出了文件。
  // 期望:前者不出卡片,后者出(与摘要面板「产物」的口径一致)。
  const sets = collectTurnOutputCards([
    user('u1'),
    tool('t1', { tool: 'file_write', success: false, summary: { verb: 'Created', object: 'x.pdf' } }),
    tool('t2', { tool: 'bash', success: false, metadata: { output_files: ['N:/Users/shao/proj/y.pdf'] } }),
  ], { cwd: CWD });
  assert.deepEqual(sets[0].files.map((f) => f.name), ['y.pdf']);
});

run('同一文件链接与工具证据写法不同只出一张,回复里的排前面', () => {
  // 场景:bash 记的是 N:/.../Report.PDF 绝对路径,回复链接写的是相对路径 report.pdf。
  // 期望:Windows 路径大小写不敏感、斜杠统一后视为同一文件;顺序以回复为先。
  const sets = collectTurnOutputCards([
    user('u1'),
    tool('t1', { tool: 'bash', metadata: { output_files: ['N:/Users/shao/proj/a.xlsx', 'N:/Users/shao/proj/Report.PDF'] } }),
    assistant('a1', '见 [report.pdf](report.pdf)'),
  ], { cwd: CWD });
  assert.deepEqual(sets[0].files.map((f) => f.name), ['report.pdf', 'a.xlsx']);
});

run('只取本轮最后一条助手正文,按用户消息切回合', () => {
  // 场景:两轮对话;第一轮中途说明里提到 draft.pdf,结尾正文给出 final.pdf;第二轮没有文件。
  // 期望:第一轮只有 final.pdf(中途说明不是交付),第二轮不产生卡片组。
  const sets = collectTurnOutputCards([
    user('u1'),
    assistant('a1', '先写 [草稿](draft.pdf)'),
    tool('t1', { tool: 'apply_patch', metadata: { files: [
      { type: 'update', path: 'draft.pdf' }, { type: 'update', path: 'final.pdf' },
    ] } }),
    assistant('a2', '完成:[最终版](final.pdf)'),
    user('u2'),
    assistant('a3', '好的'),
  ], { cwd: CWD });
  assert.equal(sets.length, 1);
  assert.equal(sets[0].userItemId, 'u1');
  assert.deepEqual(sets[0].files.map((f) => f.name), ['final.pdf']);
});

run('会话临时目录里的文件不算,worktree 工作目录本身在 .acecode 下照常算', () => {
  // 场景:脚本把中间产物写进 .acecode/tmp;worktree 会话的工作目录是
  // <repo>/.acecode/worktrees/ses-1,只按「路径里有 .acecode」判会把它全部排除。
  const wt = 'N:/repo/.acecode/worktrees/ses-1';
  const sets = collectTurnOutputCards([
    user('u1'),
    tool('t1', { tool: 'bash', metadata: { output_files: [`${wt}/out.pdf`, `${wt}/.acecode/tmp/x.pdf`, 'N:/repo/.acecode/tmp/y.pdf'] } }),
  ], { cwd: wt });
  assert.deepEqual(sets[0].files.map((f) => f.name), ['out.pdf']);
});

run('扩展名白名单:旧版 Office 格式没有预览,不画卡片', () => {
  // 场景:doc / xls / ppt 在预览里只显示「不支持」,画成卡片点了也看不了。
  assert.equal(isOutputCardPath('a.pptx'), true);
  assert.equal(isOutputCardPath('a.XLSM'), true);
  assert.equal(isOutputCardPath('a.ppt'), false);
  assert.equal(isOutputCardPath('a.md'), false);
  assert.equal(isOutputCardPath('a.txt'), false);
  assert.equal(outputCardTypeLabel('a.xlsx'), 'Excel');
  assert.equal(outputCardTypeLabel('a.pdf'), 'PDF');
});

run('回合头没有用户消息时归到开头那组', () => {
  // 场景:截断的 resume 第一条不是用户消息。期望:userItemId 为空,ChatView 把它排在
  // 第一条用户消息之前。
  const sets = collectTurnOutputCards([
    tool('t1', { tool: 'file_write', summary: { verb: 'Created', object: 'x.pdf' } }),
    assistant('a1', '[x](x.pdf)'), user('u1'),
  ], { cwd: CWD });
  assert.equal(sets.length, 1);
  assert.equal(sets[0].userItemId, '');
});

run('忽略无效条目和未完成的工具', () => {
  const pending = tool('t1', { isDone: false, summary: { verb: 'Created', object: 'pending.pdf' } });
  assert.deepEqual(collectTurnOutputCards([null, pending, assistant('a', '[预告](pending.pdf)')]), []);
});

run('超过收起上限时折叠剩余卡片', () => {
  // 场景:一个脚本一次生成 6 份 PDF。期望:先显示 4 张,其余折在「展开查看剩余 2 个文件」。
  const files = Array.from({ length: 6 }, (_, i) => ({ key: String(i) }));
  const collapsed = splitOutputCards(files, false);
  assert.equal(collapsed.visible.length, OUTPUT_CARDS_COLLAPSED_LIMIT);
  assert.equal(collapsed.hiddenCount, 2);
  assert.equal(collapsed.collapsible, true);
  assert.equal(splitOutputCards(files, true).visible.length, 6);
  assert.equal(splitOutputCards(files.slice(0, 2), false).collapsible, false);
});

run('没有候选扩展名或链接语法的正文不解析 Markdown,同一段正文只解析一次', () => {
  // 场景:流式输出时 items 每个 tick 都变,每一轮的正文都会被重新收集一遍。
  // 期望:普通回复(没有 ](,或没有 .pptx/.pdf 这类后缀)直接跳过;有候选的正文解析结果被缓存。
  let calls = 0;
  const extract = () => { calls += 1; return ['a.pdf']; };
  assert.equal(mayContainOutputLink('好的,已经改完了 src/foo.js'), false);
  assert.equal(mayContainOutputLink('见 [说明](README.md)'), false);
  assert.equal(mayContainOutputLink('见 [报告](a.PDF)'), true);
  assert.deepEqual(outputLinksInText('普通回复,没有链接', extract), []);
  assert.equal(calls, 0);
  const text = `见 [报告](a.pdf) ${Math.random()}`;
  assert.deepEqual(outputLinksInText(text, extract), ['a.pdf']);
  assert.deepEqual(outputLinksInText(text, extract), ['a.pdf']);
  assert.equal(calls, 1);
});

run('回合进行中跳过最后一轮,已结束的回合照常', () => {
  // 场景:第二轮还在流式输出(busy),它的卡片要等回合结束才画。期望:只返回第一轮。
  const items = [
    user('u1'), tool('t1', { tool: 'file_write', summary: { verb: 'Created', object: 'x.pdf' } }),
    assistant('a1', '[x](x.pdf)'),
    user('u2'), tool('t2', { tool: 'file_write', summary: { verb: 'Wrote', object: 'x.pdf' } }),
    assistant('a2', '[新版](x.pdf)'),
  ];
  assert.deepEqual(collectTurnOutputCards(items, { cwd: CWD, skipOpenTurn: true }).map((s) => s.userItemId), ['u1']);
  assert.deepEqual(collectTurnOutputCards(items, { cwd: CWD }).map((s) => s.userItemId), ['u1', 'u2']);
});

const changeSet = (groups) => ({
  key: 'k',
  userItemId: 'u1',
  userMessageId: 'm-u1',
  groups,
  summary: { fileCount: groups.length, totalAdditions: 0, totalDeletions: 0, hasChanges: groups.length > 0 },
});

run('只改了画成卡片的文件时,「已修改 N 个文件」整行不画(用户截图那一轮的原样数据)', () => {
  // 场景:无工作区会话 20261212_030148_6898。pptx_edit 用 create 新建 one-slide.pptx,
  // 摘要对象是 C:\ 开头的绝对路径;回复链接写相对路径;回合净差异记的也是相对路径
  // one-slide.pptx(文件工具写前登记检查点,所以进了「已修改」)。工作目录是页面规整后的
  // 正斜杠形式。旧行为:卡片下面再列一行「已修改 1 个文件 one-slide.pptx」,同一个文件出现两次。
  // 期望:卡片只有一张;与 Codex 相同(本轮改过的文件都有卡片 → 改动卡片不画),返回 null。
  const cwd = 'C:/Users/shao/.acecode/cache/no-workspace/20261212_030148_6898';
  const outputs = collectTurnOutputCards([
    user('u1'),
    tool('t1', { tool: 'pptx_edit', summary: { verb: 'Created', object: 'C:\\Users\\shao\\.acecode\\cache\\no-workspace\\20261212_030148_6898\\one-slide.pptx' } }),
    assistant('a1', '[打开一页 PPT：《每天进步一点》](one-slide.pptx)\n\n左边是标题和一句行动建议。'),
    tool('t2', { tool: 'task_complete', metadata: { wrap_up: { recap: '你的一页 PPT 已做好。' } } }),
  ], { cwd })[0];
  assert.deepEqual(outputs.files.map((f) => f.name), ['one-slide.pptx']);
  const changes = changeSet([{ file: 'one-slide.pptx', totalAdditions: 0, totalDeletions: 0, hunks: [] }]);
  assert.equal(changesWithoutOutputCards(changes, outputs, cwd), null);
});

run('既改代码又出卡片时,只从列表里去掉有卡片的文件,汇总重算', () => {
  // 场景:一轮里改了 src/a.js,又用 pptx_edit 新建 out/deck.pptx。Codex 的 PPT 靠脚本生成,
  // 本来不在它的改动卡片里;ACECode 的 PPT 由文件工具新建,进了回合净差异,不去掉就会和卡片重复。
  // 期望:列表只剩 a.js,文件数与加删数按剩下的重算。
  const outputs = collectTurnOutputCards([
    user('u1'),
    tool('t1', { tool: 'pptx_edit', summary: { verb: 'Created', object: 'out/deck.pptx' } }),
  ], { cwd: CWD })[0];
  const changes = changeSet([
    { file: 'src/a.js', totalAdditions: 3, totalDeletions: 1, hunks: [] },
    { file: 'out/deck.pptx', totalAdditions: 0, totalDeletions: 0, hunks: [] },
  ]);
  const kept = changesWithoutOutputCards(changes, outputs, CWD);
  assert.deepEqual(kept.groups.map((g) => g.file), ['src/a.js']);
  assert.deepEqual(kept.summary, { fileCount: 1, totalAdditions: 3, totalDeletions: 1, hasChanges: true });
  assert.notEqual(kept.key, changes.key);
  assert.equal(changes.groups.length, 2, '不改动传入的变更组');
});

run('列表里的绝对路径与卡片的相对链接大小写不同也认作同一文件', () => {
  // 场景:回合净差异记的是 N:/Users/shao/proj/OUT/Deck.PDF,回复链接写的是 out/deck.pdf。
  // 期望:Windows 路径大小写不敏感,照样从列表去掉。
  const outputs = collectTurnOutputCards([
    user('u1'), tool('t1', { tool: 'file_write', summary: { verb: 'Wrote', object: 'out/deck.pdf' } }),
    assistant('a1', '[报告](out/deck.pdf)'),
  ], { cwd: CWD })[0];
  const changes = changeSet([{ file: 'N:/Users/shao/proj/OUT/Deck.PDF', totalAdditions: 0, totalDeletions: 0, hunks: [] }]);
  assert.equal(changesWithoutOutputCards(changes, outputs, CWD), null);
});

run('这一轮没有卡片或卡片文件不在列表里时,列表原样返回', () => {
  // 场景:只改了代码没有交付文件;或脚本交付了列表以外的 PDF。
  // 期望:返回同一个对象,不重算(ChatView 的 memo 不会因此多渲染)。
  const changes = changeSet([{ file: 'src/a.js', totalAdditions: 1, totalDeletions: 0, hunks: [] }]);
  assert.equal(changesWithoutOutputCards(changes, null, CWD), changes);
  const outputs = collectTurnOutputCards([
    user('u1'), tool('t1', { tool: 'bash', metadata: { output_files: ['new.pdf'] } }),
  ], { cwd: CWD })[0];
  assert.equal(changesWithoutOutputCards(changes, outputs, CWD), changes);
  assert.equal(changesWithoutOutputCards(null, outputs, CWD), null);
});

run('Office 锁文件 ~$ 开头的不画卡片', () => {
  // 场景:用户开着 Word 时跑脚本,bash 扫工作目录会扫到 ~$报告.docx 这个锁文件。
  const sets = collectTurnOutputCards([
    user('u1'),
    tool('t1', { tool: 'bash', metadata: { output_files: ['N:/Users/shao/proj/~$报告.docx', 'N:/Users/shao/proj/报告.docx'] } }),
  ], { cwd: CWD });
  assert.deepEqual(sets[0].files.map((f) => f.name), ['报告.docx']);
});
