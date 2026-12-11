import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';
import {
  __test__,
  projectCollapsedTranscriptItems,
  soleSubagentGroupOfActivity,
} from './transcriptProjection.js';
import { fallbackToolSummary } from './toolSummaryFallback.js';
import { presentInterAgentMessage } from './interAgentMessage.js';

function run(name, fn) {
  try {
    fn();
    console.log(`[pass] ${name}`);
  } catch (error) {
    console.error(`[fail] ${name}`);
    throw error;
  }
}

function user(id, content = 'do work', ts = id * 1000) {
  return { kind: 'msg', id, role: 'user', content, ts, messageId: `u-${id}` };
}

function assistant(id, content, ts = id * 1000, extra = {}) {
  return { kind: 'msg', id, role: 'assistant', content, ts, ...extra };
}

function interAgentNotice(id, type = 'MESSAGE', status = '') {
  return presentInterAgentMessage({
    ...user(id, `report ${id}`),
    metadata: { inter_agent: { type, status, sender: `/root/worker_${id}`, recipient: '/root' } },
  });
}

function tool(id, {
  name = 'file_read',
  verb = 'Read',
  object = `file-${id}.txt`,
  isDone = true,
  success = true,
  ts = id * 1000,
  hunks = [],
  toolCallId = '',
} = {}) {
  return {
    kind: 'tool',
    id,
    ts,
    tool: {
      isDone,
      success,
      tool: name,
      toolCallId,
      summary: { verb, object, metrics: [] },
      output: success ? '' : 'command failed\nstderr details',
      hunks,
    },
  };
}

function toolWrapper(id, role, content, extra = {}) {
  return {
    kind: 'msg',
    id,
    role,
    content,
    ts: id * 1000,
    ...extra,
  };
}

function compactNotice(id, operationId, stage, content, complete = false) {
  return {
    kind: 'msg',
    id,
    messageId: `compact-${id}`,
    role: 'system',
    content,
    ts: id * 1000,
    metadata: {
      transcript_only: true,
      compact_notice: true,
      compact_notice_id: operationId,
      compact_notice_stage: stage,
      compact_notice_complete: complete,
    },
  };
}

function taskComplete(id, summary = 'done', ts = id * 1000, success = true) {
  return {
    kind: 'tool',
    id,
    ts,
    tool: {
      isTaskComplete: true,
      isDone: true,
      success,
      tool: 'task_complete',
      summary: { object: summary },
    },
  };
}

function completeSummaryTool(id, summary = 'done', ts = id * 1000) {
  return {
    kind: 'tool',
    id,
    ts,
    tool: {
      isDone: true,
      success: true,
      tool: '',
      summary: {
        verb: 'complete',
        object: 'task',
        metrics: [{ label: 'summary', value: summary }],
      },
      output: '',
    },
  };
}

run('关闭自动折叠保留完整轮次、单个工具与完成总结，重新开启恢复原投影', () => {
  const raw = [user(1), assistant(2, '先检查文件'), tool(3), tool(4), assistant(5, '检查完成'), taskComplete(6, '已完成检查')];
  const original = structuredClone(raw);
  const automatic = projectCollapsedTranscriptItems(raw);
  assert.ok(automatic.some((item) => item.kind === 'activity_summary'));
  const flat = projectCollapsedTranscriptItems(raw, { messageAutoCollapse: false });
  assert.deepEqual(flat.map((item) => item.kind), ['msg', 'msg', 'tool', 'tool', 'msg', 'completion_summary']);
  assert.deepEqual(flat.slice(0, 5).map((item) => item.id), [1, 2, 3, 4, 5]);
  assert.equal(flat.at(-1).summary, '已完成检查');
  assert.deepEqual(projectCollapsedTranscriptItems(raw, { messageAutoCollapse: true }), automatic);
  assert.deepEqual(raw, original);
});

run('关闭自动折叠对所有历史轮次生效，继续将调用与返回配对而不重复展示', () => {
  const raw = [
    user(1), assistant(2, '第一轮过程'), tool(3), assistant(4, '第一轮完成'),
    user(5), toolWrapper(6, 'tool_call', '[Tool: file_read] {"path":"README.md"}', { metadata: { tool_call_id: 'read-1' } }),
    tool(7, { toolCallId: 'read-1' }),
    toolWrapper(8, 'tool_result', 'file contents', { metadata: { tool_call_id: 'read-1' } }), assistant(9, '第二轮完成'),
  ];
  const flat = projectCollapsedTranscriptItems(raw, { messageAutoCollapse: false });
  assert.deepEqual(flat.map((item) => item.id), [1, 2, 3, 4, 5, 7, 9]);
  assert.deepEqual(flat.find((item) => item.id === 7).coveredItemIds, [6, 7, 8]);
});

run('关闭自动折叠不吞掉实时工具或等待状态，系统通知保持独立规则', () => {
  const options = { messageAutoCollapse: false, ensureLiveActivity: true, deferTrailingToolSummary: true, liveTurnId: 'turn-live' };
  const flat = projectCollapsedTranscriptItems([user(1), tool(2, { isDone: false })], options);
  assert.equal(flat[1].kind, 'tool');
  assert.equal(flat[1].tool.isDone, false);
  assert.equal(flat.at(-1).live, true);
  assert.deepEqual(flat.at(-1).collapsedItems, []);
  assert.equal(projectCollapsedTranscriptItems([], options)[0].live, true);
  const notices = [compactNotice(3, 'compact-1', 'start', '正在压缩'), compactNotice(4, 'compact-1', 'complete', '压缩完成', true)];
  const result = projectCollapsedTranscriptItems(notices, { messageAutoCollapse: false });
  assert.deepEqual(result, projectCollapsedTranscriptItems(notices, { messageAutoCollapse: true }));
  assert.equal(result[0].content, '正在压缩\n\n压缩完成');
});

function askQuestionTool(id, ts = id * 1000) {
  return {
    kind: 'tool',
    id,
    ts,
    tool: {
      isDone: true,
      success: true,
      tool: 'AskUserQuestion',
      toolCallId: 'call-ask',
      output: '',
      askUserQuestionResult: {
        items: [
          { question: '希望我直接修改还是先给出方案让你确认?', answer: '直接修改并补测试' },
          { question: '清理时机?', answer: 'onBeforeUnmount' },
        ],
      },
    },
  };
}

run('通用摘要按参数原序显示值并固定工具图标', () => {
  const summary = fallbackToolSummary('glob', '{"pattern":"**/*","path":"C:/repo","options":{"hidden":true}}');
  assert.deepEqual(summary, {
    verb: 'Glob',
    object: '**/* · C:/repo · {"hidden":true}',
    icon: '*',
    metrics: [],
  });
});

run('通用摘要折叠换行、掩码敏感值并安全处理畸形参数', () => {
  const redacted = fallbackToolSummary('mcp_echo', {
    text: 'first\n  second',
    api_key: 'private',
    nested: { db_password: 'also-private', value: 7 },
  });
  assert.equal(redacted.verb, 'Mcp_echo');
  assert.equal(redacted.object, 'first second · [REDACTED] · {"db_password":"[REDACTED]","value":7}');
  assert.equal(redacted.object.includes('private'), false);

  const malformed = fallbackToolSummary('glob', '{bad json');
  assert.equal(malformed.verb, 'Glob');
  assert.equal(malformed.object, '{bad json');
  assert.equal(malformed.icon, '*');
});

run('窄聊天栏保留完整单行工具名并只截断详情', () => {
  const activityLineSource = readFileSync(
    new URL('../components/ActivityLine.jsx', import.meta.url),
    'utf8',
  );
  const toolBlockSource = readFileSync(
    new URL('../components/ToolBlock.jsx', import.meta.url),
    'utf8',
  );

  assert.match(activityLineSource, /'whitespace-nowrap font-medium[^']*'/);
  assert.match(
    activityLineSource,
    /preserveLabel \? 'shrink-0' : 'min-w-0 max-w-\[62%\] truncate'/,
  );
  assert.match(activityLineSource, /min-w-0 truncate text-fg-mute/);
  assert.ok((toolBlockSource.match(/\bpreserveLabel\b/g) || []).length >= 3);
  assert.match(toolBlockSource, /const completedSummary = summary \|\| genericSummary;/);
});

run('普通工具展开文本统一使用带复制图标的小字号内容框', () => {
  const toolBlockSource = readFileSync(
    new URL('../components/ToolBlock.jsx', import.meta.url),
    'utf8',
  );
  const copyFrameSource = readFileSync(
    new URL('../components/CopyableCodeFrame.jsx', import.meta.url),
    'utf8',
  );
  const stylesSource = readFileSync(
    new URL('../styles/globals.css', import.meta.url),
    'utf8',
  );

  assert.match(toolBlockSource, /function ToolTextFrame\(/);
  assert.match(
    toolBlockSource,
    /ace-tool-output-frame overflow-hidden rounded-xl border border-border bg-surface/,
  );
  assert.match(toolBlockSource, /data-tool-output-frame="true"/);
  assert.ok((toolBlockSource.match(/<ToolTextFrame\b/g) || []).length >= 2);
  assert.ok((toolBlockSource.match(/fontSize: 'var\(--ace-font-size-code\)'/g) || []).length >= 1);
  assert.match(toolBlockSource, /text=\{fullToolOutput\}/);
  assert.match(toolBlockSource, /text=\{progressFrameText\}/);
  assert.match(copyFrameSource, /<VsIcon name="copy" size=\{14\}/);
  assert.match(copyFrameSource, /onClick=\{handleCopy\}/);
  assert.match(
    stylesSource,
    /\.ace-code-actions\s*\{[\s\S]*?position:\s*absolute;[\s\S]*?top:\s*6px;[\s\S]*?right:\s*6px;/,
  );
});

run('新建文件展开源码框，覆盖和编辑仍保留专用 diff', () => {
  const toolBlockSource = readFileSync(
    new URL('../components/ToolBlock.jsx', import.meta.url),
    'utf8',
  );
  const stylesSource = readFileSync(
    new URL('../styles/globals.css', import.meta.url),
    'utf8',
  );

  assert.match(
    toolBlockSource,
    /createdFile \? \(\s*<CreatedFileFrame source=\{createdFile\} metadata=\{detailMetadata\} \/>\s*\) : skillDocument \? \(\s*<SkillDocumentFrame source=\{skillDocument\} [^>]*\/>\s*\) : diffHtml \? \(/,
  );
  assert.match(toolBlockSource, /if \(createdFile \|\| !diffText\) return '';/);
  assert.match(toolBlockSource, /clsx\('ace-diff ace-tool-diff',/);
  assert.doesNotMatch(toolBlockSource, /<ToolTextFrame text=\{diffText\}/);
  assert.match(stylesSource, /\.ace-tool-created-code\s*\{/);
  assert.match(stylesSource, /:root:not\(\[data-theme="dark"\]\) \.ace-tool-created-code \.hljs-keyword/);
});

run('Created 源码框随窄聊天容器收缩且只在 pre 内横向滚动', () => {
  const toolBlockSource = readFileSync(
    new URL('../components/ToolBlock.jsx', import.meta.url),
    'utf8',
  );
  const stylesSource = readFileSync(
    new URL('../styles/globals.css', import.meta.url),
    'utf8',
  );

  assert.match(toolBlockSource, /className="w-full min-w-0 pb-2 pt-1"/);
  assert.match(
    stylesSource,
    /\.ace-tool-created-code\s*\{[\s\S]*?min-width:\s*0;[\s\S]*?width:\s*100%;[\s\S]*?max-width:\s*100%;/,
  );
  assert.match(
    stylesSource,
    /\.ace-tool-created-code > pre\s*\{[\s\S]*?min-width:\s*0;[\s\S]*?width:\s*100%;[\s\S]*?max-width:\s*100%;[\s\S]*?overflow:\s*auto;/,
  );
});

run('完成的压缩通知投影为一个可展开 Context compacted 消息', () => {
  const projected = projectCollapsedTranscriptItems([
    user(1),
    compactNotice(2, 'operation-1', 'progress', 'Compacting conversation...'),
    compactNotice(3, 'operation-1', 'checkpoint', '--- [Compact Checkpoint] ---'),
    compactNotice(4, 'operation-1', 'summary', '[Conversation summary]\nlong summary'),
    compactNotice(5, 'operation-1', 'warning', 'Heads up', true),
  ], { deferTrailingToolSummary: true });

  assert.equal(projected.length, 2);
  const compacted = projected[1];
  assert.equal(compacted.kind, 'msg');
  assert.equal(compacted.role, 'system');
  assert.equal(compacted.metadata.system_notice.code, 'context_compacted');
  assert.equal(compacted.metadata.compact_notice_complete, true);
  assert.deepEqual(compacted.coveredItemIds, [2, 3, 4, 5]);
  assert.equal(
    compacted.content,
    'Compacting conversation...\n\n'
      + '--- [Compact Checkpoint] ---\n\n'
      + '[Conversation summary]\nlong summary\n\n'
      + 'Heads up',
  );
});

run('未完成或失败的压缩通知保持逐条可见', () => {
  const progress = compactNotice(
    2, 'operation-2', 'progress', 'Compacting conversation...', false,
  );
  const error = compactNotice(3, 'operation-2', 'error', 'provider unavailable', false);
  const projected = projectCollapsedTranscriptItems([
    user(1),
    progress,
    error,
  ], { deferTrailingToolSummary: true });

  assert.deepEqual(projected, [user(1), progress, error]);
  assert.equal(projected[1].metadata.compact_notice_complete, false);
  assert.equal(projected[2].content, 'provider unavailable');
});

run('连续工具在 assistant 文本前折叠成一个 activity_summary', () => {
  const projected = projectCollapsedTranscriptItems([
    user(1),
    tool(2, { verb: 'Created', object: 'a.txt', name: 'file_write' }),
    tool(3, { verb: 'Edited', object: 'b.txt', name: 'file_edit' }),
    tool(4, { verb: 'Ran', object: 'pnpm test', name: 'bash' }),
    assistant(5, 'done'),
  ], { deferTrailingToolSummary: true });

  assert.equal(projected.length, 3);
  assert.equal(projected[1].kind, 'activity_summary');
  assert.equal(projected[1].mode, 'tools');
  assert.deepEqual(projected[1].coveredItemIds, [2, 3, 4]);
  assert.match(projected[1].title, /已创建 1 个文件/);
  assert.match(projected[1].title, /已编辑 1 个文件/);
  assert.match(projected[1].title, /已运行 1 条命令/);
  assert.match(projected[1].title, /调用 1 个工具/);
  assert.equal(projected[2].content, 'done');
});

run('文件工具摘要不重复计入调用工具数量', () => {
  const title = __test__.summarizeToolItems([
    tool(2, { verb: 'Read', object: 'a.md', name: 'file_read' }),
    tool(3, { verb: 'Read', object: 'b.md', name: 'file_read' }),
    tool(4, { verb: 'Edited', object: 'c.md', name: 'file_edit' }),
  ]);

  assert.equal(title, '已编辑 1 个文件，读取 2 个文件');
  assert.doesNotMatch(title, /调用/);
});

run('非文件工具不会仅因 Read 摘要词被当成文件读取', () => {
  const title = __test__.summarizeToolItems([
    tool(2, { verb: 'Read', object: 'needle', name: 'grep' }),
  ]);

  assert.equal(title, '调用 1 个工具');
});

run('折叠活动摘要使用持久 ISO timestamp', () => {
  const toolTs = '2026-05-01T01:02:03Z';
  const projected = projectCollapsedTranscriptItems([
    { kind: 'msg', id: 1, role: 'user', content: 'do work', timestamp: '2026-05-01T01:02:00Z' },
    {
      kind: 'tool',
      id: 2,
      timestamp: toolTs,
      tool: {
        isDone: true,
        success: true,
        tool: 'bash',
        summary: { verb: 'Ran', object: 'date', metrics: [] },
        output: '',
        hunks: [],
      },
    },
    { kind: 'msg', id: 3, role: 'assistant', content: 'done', timestamp: '2026-05-01T01:02:05Z' },
  ], { deferTrailingToolSummary: true });

  assert.deepEqual(projected.map((item) => item.kind), ['msg', 'activity_summary', 'msg']);
  assert.equal(projected[1].ts, Date.parse(toolTs));
});

run('空 assistant 和工具调用返回行不会把连续工具拆成多个摘要', () => {
  const projected = projectCollapsedTranscriptItems([
    user(1),
    assistant(2, ''),
    tool(3, { verb: 'Ran', object: 'cmd 1', name: 'bash' }),
    { kind: 'msg', id: 4, role: 'tool_result', content: 'ok', ts: 4000 },
    assistant(5, ''),
    tool(6, { verb: 'Ran', object: 'cmd 2', name: 'bash' }),
    { kind: 'msg', id: 7, role: 'tool_call', content: '[Tool: bash] cmd 3', ts: 7000 },
    tool(8, { verb: 'Ran', object: 'cmd 3', name: 'bash' }),
    assistant(9, 'all commands finished'),
  ], { deferTrailingToolSummary: true });

  assert.deepEqual(projected.map((item) => item.kind), ['msg', 'activity_summary', 'msg']);
  assert.equal(projected[1].mode, 'tools');
  assert.equal(projected[1].title, '已运行 3 条命令，调用 3 个工具');
  assert.deepEqual(projected[1].coveredItemIds, [2, 3, 4, 5, 6, 7, 8]);
  assert.equal(projected[2].content, 'all commands finished');
});

run('流式尾部工具段未遇到文字时只投影一个稳定活动行', () => {
  const projected = projectCollapsedTranscriptItems([
    user(1),
    tool(2, { verb: 'Read', object: 'a.md', name: 'file_read' }),
    tool(3, { verb: 'Read', object: 'b.md', name: 'file_read' }),
    tool(4, { verb: 'Created', object: 'c.md', name: 'file_write' }),
  ], { deferTrailingToolSummary: true });

  assert.deepEqual(projected.map((item) => item.kind), ['msg', 'activity_summary']);
  assert.equal(projected[1].mode, 'live');
  assert.equal(projected[1].collapsedItems.length, 3);
  assert.equal(projected[1].collapsedItems[2].tool.summary.object, 'c.md');
});

run('流式尾部结构化工具隐藏冗余 tool_call 和 tool_result 包装行', () => {
  const projected = projectCollapsedTranscriptItems([
    user(1),
    { kind: 'msg', id: 2, role: 'tool_call', content: '[Tool: bash] {"command":"mkdir app"}', ts: 2000 },
    tool(3, { verb: 'Ran', object: 'mkdir app', name: 'bash' }),
    { kind: 'msg', id: 4, role: 'tool_result', content: '(no output)', ts: 4000 },
    { kind: 'msg', id: 5, role: 'tool_call', content: '[Tool: file_write] {"file_path":"app/index.html"}', ts: 5000 },
    tool(6, { verb: 'Created', object: 'app/index.html', name: 'file_write' }),
    { kind: 'msg', id: 7, role: 'tool_result', content: 'Created file: app/index.html', ts: 7000 },
  ], { deferTrailingToolSummary: true });

  assert.deepEqual(projected.map((item) => item.kind), ['msg', 'activity_summary']);
  assert.deepEqual(projected.map((item) => item.role).filter(Boolean), ['user']);
  assert.equal(projected[1].mode, 'live');
  assert.deepEqual(
    projected[1].collapsedItems.map((item) => item.tool.summary.object),
    ['mkdir app', 'app/index.html'],
  );
});

run('并行只读工具批量包装行不会误报旧记录缺少请求参数', () => {
  const projected = projectCollapsedTranscriptItems([
    user(1),
    toolWrapper(2, 'tool_call', '[Tool: file_read] {"file_path":"a.cpp"}'),
    toolWrapper(3, 'tool_call', '[Tool: file_read] {"file_path":"b.cpp"}'),
    toolWrapper(4, 'tool_call', '[Tool: grep] {"pattern":"needle"}'),
    tool(5, { verb: 'Read', object: 'a.cpp', name: 'file_read', toolCallId: 'call-a' }),
    tool(6, { verb: 'Read', object: 'b.cpp', name: 'file_read', toolCallId: 'call-b' }),
    tool(7, { verb: 'Read', object: 'grep results', name: 'grep', toolCallId: 'call-grep' }),
    toolWrapper(8, 'tool_result', 'A result'),
    toolWrapper(9, 'tool_result', 'B result'),
    toolWrapper(10, 'tool_result', 'grep result'),
    assistant(11, 'continue'),
  ], { deferTrailingToolSummary: true });

  assert.deepEqual(projected.map((item) => item.kind), ['msg', 'activity_summary', 'msg']);
  assert.equal(projected[1].mode, 'tools');
  assert.equal(projected[1].collapsedItems.length, 3);
  assert.equal(projected[1].collapsedItems.some((item) => item.role === 'tool_result'), false);
  assert.equal(JSON.stringify(projected).includes('请求未记录'), false);
  assert.deepEqual(projected[1].collapsedItems.map((item) => item.tool.toolCallId), ['call-a', 'call-b', 'call-grep']);
});

run('没有结构化工具时也用稳定活动行承载 legacy wrapper', () => {
  const projected = projectCollapsedTranscriptItems([
    user(1),
    toolWrapper(2, 'tool_call', '[Tool: legacy] {}'),
    toolWrapper(3, 'tool_result', 'legacy output'),
  ], { deferTrailingToolSummary: true });

  assert.deepEqual(projected.map((item) => item.kind), ['msg', 'activity_summary']);
  assert.equal(projected[1].mode, 'live');
  assert.deepEqual(projected[1].coveredItemIds, [2, 3]);
  const legacy = projected[1].collapsedItems[0];
  assert.equal(legacy.kind, 'tool');
  assert.equal(legacy.tool.summary.verb, 'Legacy');
  assert.equal(legacy.tool.summary.icon, '*');
  assert.match(legacy.tool.output, /\[Tool: legacy\]/);
  assert.match(legacy.tool.output, /legacy output/);
});

run('连续 legacy 工具返回标签在 assistant 文本前折叠成工具摘要', () => {
  const projected = projectCollapsedTranscriptItems([
    user(1),
    { kind: 'msg', id: 2, role: 'tool_result', content: '{"available_skills":["a","b"]}', ts: 2000 },
    { kind: 'msg', id: 3, role: 'tool_result', content: '{"available_categories":["general"]}', ts: 3000 },
    assistant(4, 'continue'),
  ], { deferTrailingToolSummary: true });

  assert.deepEqual(projected.map((item) => item.kind), ['msg', 'activity_summary', 'msg']);
  assert.equal(projected[1].mode, 'tools');
  assert.equal(projected[1].title, '调用 2 个工具');
  assert.deepEqual(projected[1].coveredItemIds, [2, 3]);
  assert.equal(projected[1].collapsedItems.length, 2);
  assert.equal(projected[1].collapsedItems[0].kind, 'tool');
  assert.equal(projected[1].collapsedItems[0].tool.summary.verb, 'Tool');
  assert.match(projected[1].collapsedItems[0].tool.output, /工具调用\n请求未记录/);
  assert.match(projected[1].collapsedItems[0].tool.output, /工具返回\n\{"available_skills"/);
  assert.match(projected[1].collapsedItems[1].tool.output, /工具返回\n\{"available_categories"/);
  assert.equal(JSON.stringify(projected).includes('工具调用 / 返回'), false);
  assert.equal(projected[2].content, 'continue');
});

run('运行中的结构化工具隐藏前置 tool_call 包装行', () => {
  const running = tool(3, { isDone: false, name: 'bash', verb: 'Ran' });
  const projected = projectCollapsedTranscriptItems([
    user(1),
    toolWrapper(2, 'tool_call', '[Tool: bash] {"command":"pnpm test"}'),
    running,
  ], { deferTrailingToolSummary: true });

  assert.deepEqual(projected.map((item) => item.kind), ['msg', 'activity_summary']);
  assert.equal(projected[1].mode, 'live');
  assert.equal(projected[1].collapsedItems[0].tool.isDone, false);
  assert.deepEqual(projected[1].coveredItemIds, [2, 3]);
});

run('运行中的结构化工具按 tool_call_id 隐藏调用包装行', () => {
  const projected = projectCollapsedTranscriptItems([
    user(1),
    toolWrapper(2, 'tool_call', '[Tool: bash] {"command":"pnpm test"}', { tool_call_id: 'call-run' }),
    assistant(3, ' ', 3000, { streaming: true }),
    tool(4, { isDone: false, name: 'bash', verb: 'Ran', object: 'pnpm test', toolCallId: 'call-run' }),
  ], { deferTrailingToolSummary: true });

  assert.deepEqual(projected.map((item) => item.kind), ['msg', 'activity_summary']);
  assert.equal(projected[1].mode, 'live');
  const runningTool = projected[1].collapsedItems.find((item) => item.kind === 'tool');
  assert.equal(runningTool.tool.toolCallId, 'call-run');
  assert.equal(runningTool.tool.isDone, false);
  assert.deepEqual([...projected[1].coveredItemIds].sort((a, b) => a - b), [2, 3, 4]);
});

run('完成工具按 tool_call_id 合并调用和返回包装行', () => {
  const projected = projectCollapsedTranscriptItems([
    user(1),
    toolWrapper(2, 'tool_call', '[Tool: bash] {"command":"pnpm test"}', { tool_call_id: 'call-done' }),
    tool(3, { name: 'bash', verb: 'Ran', object: 'pnpm test', toolCallId: 'call-done' }),
    toolWrapper(4, 'tool_result', 'ok', { tool_call_id: 'call-done' }),
    assistant(5, 'done'),
  ], { deferTrailingToolSummary: true });

  assert.deepEqual(projected.map((item) => item.kind), ['msg', 'activity_summary', 'msg']);
  assert.equal(projected[1].mode, 'tools');
  assert.deepEqual(projected[1].coveredItemIds, [2, 3, 4]);
  assert.equal(projected[1].collapsedItems.length, 1);
  assert.equal(projected[1].collapsedItems[0].kind, 'tool');
  assert.equal(projected[1].collapsedItems[0].tool.toolCallId, 'call-done');
  assert.equal(projected[2].content, 'done');
});

run('AskUserQuestion 确认卡片工具不折叠进 activity_summary', () => {
  const projected = projectCollapsedTranscriptItems([
    user(1),
    toolWrapper(2, 'tool_call', '[Tool: AskUserQuestion] {}', { tool_call_id: 'call-ask' }),
    askQuestionTool(3),
    toolWrapper(4, 'tool_result', 'User has answered your questions: "Q?"="A"', { tool_call_id: 'call-ask' }),
    assistant(5, 'continue'),
  ], { deferTrailingToolSummary: true });

  assert.deepEqual(projected.map((item) => item.kind), ['msg', 'tool', 'msg']);
  assert.equal(projected[1].tool.tool, 'AskUserQuestion');
  assert.equal(projected[1].tool.askUserQuestionResult.items.length, 2);
  assert.deepEqual(projected[1].coveredItemIds, [2, 3, 4]);
  assert.equal(projected[2].content, 'continue');
});

run('同名并行工具按 tool_call_id 各自归并包装行', () => {
  const projected = projectCollapsedTranscriptItems([
    user(1),
    toolWrapper(2, 'tool_call', '[Tool: grep] {"q":"A"}', { tool_call_id: 'call-a' }),
    toolWrapper(3, 'tool_call', '[Tool: grep] {"q":"B"}', { tool_call_id: 'call-b' }),
    tool(4, { name: 'grep', verb: 'Read', object: 'A', toolCallId: 'call-a' }),
    tool(5, { name: 'grep', verb: 'Read', object: 'B', toolCallId: 'call-b' }),
    toolWrapper(6, 'tool_result', 'B result', { tool_call_id: 'call-b' }),
    toolWrapper(7, 'tool_result', 'A result', { tool_call_id: 'call-a' }),
    assistant(8, 'done'),
  ], { deferTrailingToolSummary: true });

  assert.deepEqual(projected.map((item) => item.kind), ['msg', 'activity_summary', 'msg']);
  assert.equal(projected[1].collapsedItems.length, 2);
  const [first, second] = projected[1].collapsedItems;
  assert.equal(first.tool.toolCallId, 'call-a');
  assert.equal(second.tool.toolCallId, 'call-b');
  assert.deepEqual(first.coveredItemIds, [2, 4, 7]);
  assert.deepEqual(second.coveredItemIds, [3, 5, 6]);
  assert.equal(projected[1].collapsedItems.some((item) => item.role === 'tool_call' || item.role === 'tool_result'), false);
});

// ── 子代理调用分组 ───────────────────────────────────────────────
// spawn_subagent / wait_subagent 工具项。metadata.subagent_session_id 是
// 子会话跳转钥匙;wait_subagent 额外把 session_id 放在 args。
function subagentTool(id, {
  name = 'spawn_subagent',
  sessionId = '',
  prompt = '',
  isDone = true,
  ts = id * 1000,
} = {}) {
  return {
    kind: 'tool',
    id,
    ts,
    tool: {
      isDone,
      success: true,
      tool: name,
      summary: { verb: '子代理', object: prompt, metrics: [] },
      args: { prompt, session_id: name === 'wait_subagent' ? sessionId : undefined },
      metadata: sessionId ? { subagent_session_id: sessionId } : null,
      output: '',
    },
  };
}

run('groupSubagentTools 把 spawn/wait 按子会话 id 去重合并成一个分组', () => {
  // 触发场景:fan-out —— 3 次 spawn(wait=false)+ 3 次 wait,共 6 个工具项。
  // 期望行为:按 subagent_session_id 去重成 3 个智能体条目,wait 折叠进来不单列;
  // prompt 由 spawn 提供,coveredItemIds 覆盖全部 6 项。
  const grouped = __test__.groupSubagentTools([
    subagentTool(2, { name: 'spawn_subagent', sessionId: 'A', prompt: '查看 random-fun' }),
    subagentTool(3, { name: 'spawn_subagent', sessionId: 'B', prompt: '查看 cpp_project' }),
    subagentTool(4, { name: 'spawn_subagent', sessionId: 'C', prompt: '查看 random_e6391db9' }),
    subagentTool(5, { name: 'wait_subagent', sessionId: 'A' }),
    subagentTool(6, { name: 'wait_subagent', sessionId: 'B' }),
    subagentTool(7, { name: 'wait_subagent', sessionId: 'C' }),
  ]);

  assert.equal(grouped.length, 1);
  assert.equal(grouped[0].kind, 'subagent_group');
  assert.deepEqual(grouped[0].agents.map((a) => a.sessionId), ['A', 'B', 'C']);
  assert.equal(grouped[0].agents[0].prompt, '查看 random-fun');
  assert.deepEqual(grouped[0].coveredItemIds, [2, 3, 4, 5, 6, 7]);
});

run('groupSubagentTools 不改动非子代理工具，文本边界拆开子代理分组', () => {
  // 触发场景:bash 工具 + spawn A + assistant 文本 + spawn B。
  // 期望行为:bash 原样;assistant 文本结束前一活动段，A、B 不跨段合并。
  const grouped = __test__.groupSubagentTools([
    tool(2, { name: 'bash', verb: 'Ran', object: 'ls' }),
    subagentTool(3, { sessionId: 'A', prompt: 'p' }),
    assistant(4, 'mid'),
    subagentTool(5, { sessionId: 'B', prompt: 'q' }),
  ]);

  assert.deepEqual(grouped.map((i) => i.kind), ['tool', 'subagent_group', 'msg', 'subagent_group']);
  assert.deepEqual(grouped[1].agents.map((a) => a.sessionId), ['A']);
  assert.equal(grouped[2].content, 'mid');
  assert.deepEqual(grouped[3].agents.map((a) => a.sessionId), ['B']);
});

run('spawn 点火与 wait 收结果被可见文本隔开时成为两个活动段', () => {
  // 回归(截图问题):fan-out 4 个子 agent —— 4 次 spawn(wait=false)点火,
  // 中间一段 assistant 推理,再 4 次 wait 收结果。spawn 与 wait 指向同一批
  // 子会话；可见 assistant 文本是稳定活动行的边界，所以保留前后两个分组。
  const grouped = __test__.groupSubagentTools([
    subagentTool(2, { name: 'spawn_subagent', sessionId: 'A', prompt: '看 animal_cat' }),
    subagentTool(3, { name: 'spawn_subagent', sessionId: 'B', prompt: '看 drink_oolong_tea' }),
    subagentTool(4, { name: 'spawn_subagent', sessionId: 'C', prompt: '看 place_kyoto' }),
    subagentTool(5, { name: 'spawn_subagent', sessionId: 'D', prompt: '看 random' }),
    assistant(6, '现在等待四个子代理返回'),
    subagentTool(7, { name: 'wait_subagent', sessionId: 'A' }),
    subagentTool(8, { name: 'wait_subagent', sessionId: 'B' }),
    subagentTool(9, { name: 'wait_subagent', sessionId: 'C' }),
    subagentTool(10, { name: 'wait_subagent', sessionId: 'D' }),
  ]);

  const groups = grouped.filter((i) => i.kind === 'subagent_group');
  assert.equal(groups.length, 2);
  assert.deepEqual(groups[0].agents.map((a) => a.sessionId), ['A', 'B', 'C', 'D']);
  assert.equal(groups[0].agents[0].prompt, '看 animal_cat');
  assert.deepEqual(groups[1].agents.map((a) => a.sessionId), ['A', 'B', 'C', 'D']);
  // 中间的 assistant 推理仍保留一行
  assert.equal(grouped.some((i) => i.kind === 'msg' && i.content === '现在等待四个子代理返回'), true);
});

run('唯一尚未拿到子会话 id 的 spawn 不分组（避免「0 个智能体」）', () => {
  // 触发场景:wait=true 阻塞中,spawn 还没 tool_end,metadata 为空。
  // 期望行为:不聚成 subagent_group,原样保留工具项,等 id 就绪后再分组。
  const running = subagentTool(2, { sessionId: '', prompt: 'p', isDone: false });
  const grouped = __test__.groupSubagentTools([running]);

  assert.equal(grouped.length, 1);
  assert.equal(grouped[0].kind, 'tool');
});

run('reload 后工具名丢失也能靠 metadata.subagent_session_id 识别并分组', () => {
  // 回归:持久化的 tool_result 消息不带工具名字段,重建出 tool.tool=''。
  // 期望行为:仍按 metadata.subagent_session_id 识别为子代理项并分组,标题退到
  // 落盘的 summary.object(spawn 时的 prompt)。
  const reloaded = (id, sessionId, promptObject) => ({
    kind: 'tool',
    id,
    ts: id * 1000,
    tool: {
      isDone: true,
      success: true,
      tool: '',
      args: null,
      summary: { verb: '子代理', object: promptObject, metrics: [] },
      metadata: { subagent_session_id: sessionId },
      output: '',
    },
  });
  const grouped = __test__.groupSubagentTools([
    reloaded(2, 'A', '查看 random-fun'),
    reloaded(3, 'B', '查看 cpp_project'),
  ]);

  assert.equal(grouped.length, 1);
  assert.equal(grouped[0].kind, 'subagent_group');
  assert.deepEqual(grouped[0].agents.map((a) => a.sessionId), ['A', 'B']);
  assert.equal(grouped[0].agents[0].prompt, '查看 random-fun');
});

run('projectCollapsedTranscriptItems 把子代理调用放进统一活动行', () => {
  // 触发场景:一轮里 spawn A/B 后跟一段 assistant 汇总文本。
  // 期望行为:外层仍只有统一 activity_summary，展开后保留 subagent_group 交互。
  const projected = projectCollapsedTranscriptItems([
    user(1),
    subagentTool(2, { sessionId: 'A', prompt: '查看 random-fun' }),
    subagentTool(3, { sessionId: 'B', prompt: '查看 cpp_project' }),
    assistant(4, '汇总完成', 4000, { streaming: true }),
  ], { deferTrailingToolSummary: true });

  assert.deepEqual(projected.map((i) => i.kind), ['msg', 'activity_summary', 'msg']);
  assert.equal(projected[1].collapsedItems[0].kind, 'subagent_group');
  assert.equal(projected[1].collapsedItems[0].agents.length, 2);
  assert.equal(projected[1].title, '调用了 2 个智能体');
  assert.equal(projected[2].content, '汇总完成');
});

// 触发场景:用户让模型派 3 个子代理,模型 spawn A/B/C(每次一条带工具调用、没有正文的助手消息)
// 后再一起 wait,最后写总结并 task_complete;回合落定后折成「已处理」。
// 期望行为:「已处理」里那行工具汇总只包着一个子代理分组,soleSubagentGroupOfActivity 认出它,
// 渲染层展开汇总行就直接列出 3 个智能体;「已处理」本身不算。
// 回归:对话里「调用了 3 个智能体」叠两行(外层汇总行 + 里面的分组行),要点两次才看到智能体。
run('只包着子代理分组的工具汇总行直接认出那个分组（落定与刷新后两种形态）', () => {
  const reloaded = (id, sessionId, promptObject) => ({
    kind: 'tool',
    id,
    ts: id * 1000,
    tool: {
      isDone: true,
      success: true,
      tool: '',
      args: null,
      summary: { verb: '子代理', object: promptObject, metrics: [] },
      metadata: { subagent_session_id: sessionId },
      output: '',
    },
  });
  const shapes = {
    live: [
      assistant(2, ''),
      subagentTool(3, { name: 'spawn_subagent', sessionId: 'A', prompt: '一号' }),
      assistant(4, ''),
      subagentTool(5, { name: 'spawn_subagent', sessionId: 'B', prompt: '二号' }),
      assistant(6, ''),
      subagentTool(7, { name: 'spawn_subagent', sessionId: 'C', prompt: '三号' }),
      assistant(8, ''),
      subagentTool(9, { name: 'wait_subagent', sessionId: 'A' }),
      subagentTool(10, { name: 'wait_subagent', sessionId: 'B' }),
      subagentTool(11, { name: 'wait_subagent', sessionId: 'C' }),
    ],
    // 刷新后持久化的 tool_result 不带工具名,只剩 metadata 里的子会话 id。
    reloaded: [
      reloaded(3, 'A', '一号'),
      reloaded(5, 'B', '二号'),
      reloaded(7, 'C', '三号'),
      reloaded(9, 'A', ''),
      reloaded(10, 'B', ''),
      reloaded(11, 'C', ''),
    ],
  };
  for (const [shape, activity] of Object.entries(shapes)) {
    const projected = projectCollapsedTranscriptItems([
      user(1),
      ...activity,
      assistant(12, '三个子代理都完成了'),
      taskComplete(13, '三个子代理都完成了'),
    ]);
    const processed = projected.find((i) => i.kind === 'activity_summary' && i.mode === 'processed');
    assert.ok(processed, shape);
    assert.equal(soleSubagentGroupOfActivity(processed), null, shape);
    const summaries = processed.detailItems.filter((i) => i.kind === 'activity_summary');
    assert.equal(summaries.length, 1, shape);
    assert.equal(summaries[0].title, '调用了 3 个智能体', shape);
    const group = soleSubagentGroupOfActivity(summaries[0]);
    assert.ok(group, shape);
    assert.equal(group.kind, 'subagent_group', shape);
    assert.deepEqual(group.agents.map((a) => a.sessionId), ['A', 'B', 'C'], shape);
  }
});

// 触发场景:回合还在跑,只派了子代理(实时行「正在运行 N 个智能体」);回合中途派完子代理后模型
// 开始写正文(那段落定成「调用了 N 个智能体」);另一段里先读了文件再派子代理。
// 期望行为:实时行与中途落定的行都直接认出分组——这两种行里夹着带工具调用、没有正文的助手
// 消息(嵌套渲染时被隐藏),不能因为它们就不拍平;混合段(「读取 1 个文件，调用了 2 个智能体」)
// 返回 null,展开后仍是文件行 + 可展开的「调用了 2 个智能体」一行,两句话不重复。
run('实时与中途落定的子代理行认出分组，混合段不拍平', () => {
  const live = projectCollapsedTranscriptItems([
    user(1),
    assistant(2, ''),
    subagentTool(3, { sessionId: 'A', prompt: '一号', isDone: false }),
    assistant(4, ''),
    subagentTool(5, { sessionId: 'B', prompt: '二号', isDone: false }),
  ], { deferTrailingToolSummary: true });
  const liveRow = live.find((i) => i.kind === 'activity_summary');
  assert.equal(liveRow.mode, 'live');
  assert.equal(liveRow.collapsedItems.some((i) => i.kind === 'msg' && i.role === 'assistant'), true);
  assert.deepEqual(soleSubagentGroupOfActivity(liveRow)?.agents.map((a) => a.sessionId), ['A', 'B']);

  const midTurn = projectCollapsedTranscriptItems([
    user(1),
    assistant(2, ''),
    subagentTool(3, { sessionId: 'A', prompt: '一号' }),
    assistant(4, ''),
    subagentTool(5, { sessionId: 'B', prompt: '二号' }),
    assistant(6, '正在汇总', 6000, { streaming: true }),
  ], { deferTrailingToolSummary: true });
  const midRow = midTurn.find((i) => i.kind === 'activity_summary');
  assert.equal(midRow.mode, 'tools');
  assert.equal(midRow.title, '调用了 2 个智能体');
  assert.equal(midRow.collapsedItems.some((i) => i.kind === 'msg' && i.role === 'assistant'), true);
  assert.deepEqual(soleSubagentGroupOfActivity(midRow)?.agents.map((a) => a.sessionId), ['A', 'B']);

  const mixed = projectCollapsedTranscriptItems([
    user(1),
    tool(2, { name: 'file_read', verb: 'Read', object: 'a.txt' }),
    subagentTool(3, { sessionId: 'A', prompt: '一号' }),
    subagentTool(4, { sessionId: 'B', prompt: '二号' }),
    assistant(5, '汇总完成', 5000, { streaming: true }),
  ], { deferTrailingToolSummary: true });
  const mixedRow = mixed.find((i) => i.kind === 'activity_summary');
  assert.equal(mixedRow.title, '读取 1 个文件，调用了 2 个智能体');
  assert.equal(soleSubagentGroupOfActivity(mixedRow), null);

  // 只有工具、没有子代理,以及非汇总行,都不算。
  assert.equal(soleSubagentGroupOfActivity({ kind: 'activity_summary', mode: 'tools', collapsedItems: [tool(2)] }), null);
  assert.equal(soleSubagentGroupOfActivity({ kind: 'subagent_group', agents: [{ sessionId: 'A' }] }), null);
  assert.equal(soleSubagentGroupOfActivity(null), null);
});

run('相邻 legacy 调用和返回折叠时保持为一个详情项', () => {
  const projected = projectCollapsedTranscriptItems([
    user(1),
    toolWrapper(2, 'tool_call', '[Tool: legacy] {"x":1}'),
    toolWrapper(3, 'tool_result', 'legacy output'),
    assistant(4, 'continue'),
  ], { deferTrailingToolSummary: true });

  assert.deepEqual(projected.map((item) => item.kind), ['msg', 'activity_summary', 'msg']);
  assert.equal(projected[1].title, '调用 1 个工具');
  assert.equal(projected[1].collapsedItems.length, 1);
  assert.deepEqual(projected[1].collapsedItems[0].coveredItemIds, [2, 3]);
  const legacy = projected[1].collapsedItems[0];
  assert.equal(legacy.kind, 'tool');
  assert.equal(legacy.tool.summary.verb, 'Legacy');
  assert.equal(legacy.tool.summary.object, '1');
  assert.match(legacy.tool.output, /工具调用\n\[Tool: legacy\]/);
  assert.match(legacy.tool.output, /工具返回\nlegacy output/);
  assert.equal(JSON.stringify(legacy).includes('工具调用 / 返回'), false);
});

run('不相邻的 ambiguous legacy wrapper 分别转换但不会被推断合并', () => {
  const normalized = __test__.normalizeToolInvocationItems([
    toolWrapper(2, 'tool_call', '[Tool: legacy] {"x":1}'),
    assistant(3, 'visible separator'),
    toolWrapper(4, 'tool_result', 'legacy output'),
  ]);

  assert.deepEqual(normalized.map((item) => item.kind), ['tool', 'msg', 'tool']);
  assert.equal(normalized[0].tool.summary.object, '1');
  assert.match(normalized[0].tool.output, /结果未记录/);
  assert.equal(normalized[2].tool.summary.verb, 'Tool');
  assert.match(normalized[2].tool.output, /请求未记录/);
});

run('并行同名旧工具按 tool_call_id 匹配各自参数和返回', () => {
  const normalized = __test__.normalizeToolInvocationItems([
    toolWrapper(2, 'tool_call', '[Tool: glob] {"pattern":"A","path":"one"}', { tool_call_id: 'call-a' }),
    toolWrapper(3, 'tool_call', '[Tool: glob] {"pattern":"B","path":"two"}', { tool_call_id: 'call-b' }),
    toolWrapper(4, 'tool_result', 'B result', { tool_call_id: 'call-b' }),
    toolWrapper(5, 'tool_result', 'A result', { tool_call_id: 'call-a' }),
  ]);

  assert.equal(normalized.length, 2);
  assert.deepEqual(normalized.map((item) => item.tool.toolCallId), ['call-a', 'call-b']);
  assert.deepEqual(normalized.map((item) => item.tool.summary.object), ['A · one', 'B · two']);
  assert.match(normalized[0].tool.output, /A result/);
  assert.match(normalized[1].tool.output, /B result/);
});

run('畸形和仅调用记录都转换为结构化工具项', () => {
  const normalized = __test__.normalizeToolInvocationItems([
    toolWrapper(2, 'tool_call', '[Tool: glob] {bad json'),
  ]);

  assert.equal(normalized.length, 1);
  assert.equal(normalized[0].kind, 'tool');
  assert.equal(normalized[0].tool.summary.verb, 'Glob');
  assert.equal(normalized[0].tool.summary.object, '{bad json');
  assert.equal(normalized[0].tool.metadata.legacy_arguments_malformed, true);
  assert.match(normalized[0].tool.output, /结果未记录/);
});

run('正常投影后工具包装角色不会进入旧 SystemRow 路径', () => {
  const projected = projectCollapsedTranscriptItems([
    user(1),
    toolWrapper(2, 'tool_call', '[Tool: glob] {"pattern":"*.js"}'),
    toolWrapper(3, 'tool_result', 'ok'),
    toolWrapper(4, 'tool_result', '[Error] missing request'),
    assistant(5, 'done'),
  ], { deferTrailingToolSummary: true });

  const serialized = JSON.stringify(projected);
  assert.equal(serialized.includes('"role":"tool_call"'), false);
  assert.equal(serialized.includes('"role":"tool_result"'), false);
  assert.equal(serialized.includes('工具调用 / 返回'), false);
  const summary = projected.find((item) => item.kind === 'activity_summary');
  assert.equal(summary.collapsedItems[1].tool.success, false);
});

run('流式遇到 assistant 文字时立刻合并前面的连续工具', () => {
  const projected = projectCollapsedTranscriptItems([
    user(1),
    tool(2, { verb: 'Read', object: 'a.md', name: 'file_read' }),
    tool(3, { verb: 'Read', object: 'b.md', name: 'file_read' }),
    tool(4, { verb: 'Created', object: 'c.md', name: 'file_write' }),
    assistant(5, 'I found the files', 5000, { streaming: true }),
  ], { deferTrailingToolSummary: true });

  assert.deepEqual(projected.map((item) => item.kind), ['msg', 'activity_summary', 'msg']);
  assert.equal(projected[1].mode, 'tools');
  assert.equal(projected[1].title, '已创建 1 个文件，读取 2 个文件');
  assert.deepEqual(projected[1].coveredItemIds, [2, 3, 4]);
  assert.equal(projected[2].content, 'I found the files');
});

run('流式工具之间的空白 assistant 占位不会拆分工具摘要', () => {
  const projected = projectCollapsedTranscriptItems([
    user(1),
    tool(2, { verb: 'Read', object: 'a.md', name: 'file_read' }),
    assistant(3, ' ', 3000, { streaming: true }),
    tool(4, { verb: 'Read', object: 'b.md', name: 'file_read' }),
    assistant(5, '\n', 5000, { streaming: true }),
    tool(6, { verb: 'Created', object: 'c.md', name: 'file_write' }),
    assistant(7, 'Visible answer', 7000, { streaming: true }),
  ], { deferTrailingToolSummary: true });

  assert.deepEqual(projected.map((item) => item.kind), ['msg', 'activity_summary', 'msg']);
  assert.equal(projected[1].mode, 'tools');
  assert.equal(projected[1].title, '已创建 1 个文件，读取 2 个文件');
  assert.deepEqual(projected[1].coveredItemIds, [2, 3, 4, 5, 6]);
  assert.equal(projected[2].content, 'Visible answer');
});

run('streaming assistant 开始时把前一工具行切换为汇总但保持活动行', () => {
  const running = tool(2, { isDone: false, name: 'bash', verb: 'Ran' });
  const streaming = assistant(3, 'partial', 3000, { streaming: true });
  const projected = projectCollapsedTranscriptItems([
    user(1),
    running,
    streaming,
  ]);

  assert.equal(projected.length, 3);
  assert.equal(projected[1].kind, 'activity_summary');
  assert.equal(projected[1].mode, 'tools');
  assert.equal(projected[1].collapsedItems[0], running);
  assert.equal(projected[2], streaming);
});

run('loading、连续工具和文字边界复用同一活动段 key', () => {
  const options = {
    deferTrailingToolSummary: true,
    ensureLiveActivity: true,
    liveTurnId: 'turn-stable',
  };
  const loading = projectCollapsedTranscriptItems([user(1)], options);
  const firstTool = projectCollapsedTranscriptItems([
    user(1),
    tool(2, { isDone: false, name: 'bash', verb: 'Ran', object: 'first' }),
  ], options);
  const secondTool = projectCollapsedTranscriptItems([
    user(1),
    tool(2, { isDone: true, name: 'bash', verb: 'Ran', object: 'first' }),
    tool(3, { isDone: false, name: 'bash', verb: 'Ran', object: 'second' }),
  ], options);
  const textStarted = projectCollapsedTranscriptItems([
    user(1),
    tool(2, { isDone: true, name: 'bash', verb: 'Ran', object: 'first' }),
    tool(3, { isDone: true, name: 'bash', verb: 'Ran', object: 'second' }),
    assistant(4, '开始输出正文', 4000, { streaming: true }),
  ], options);

  const stableId = 'activity:turn:turn-stable:0';
  assert.equal(loading[1].id, stableId);
  assert.equal(firstTool[1].id, stableId);
  assert.equal(secondTool[1].id, stableId);
  assert.equal(textStarted[1].id, stableId);
  assert.equal(loading[1].mode, 'live');
  assert.equal(firstTool[1].mode, 'live');
  assert.equal(secondTool[1].title, 'Ran · second');
  assert.deepEqual(secondTool[1].collapsedItems.map((item) => item.id), [2, 3]);
  assert.equal(textStarted[1].mode, 'tools');
  assert.equal(textStarted[1].title, '已运行 2 条命令，调用 2 个工具');
  assert.equal(textStarted[2].content, '开始输出正文');
  assert.equal(textStarted[3].id, 'activity:turn:turn-stable:1');
  assert.equal(textStarted[3].mode, 'live');
});

run('并行运行工具的收起首行只显示并行数量', () => {
  const projected = projectCollapsedTranscriptItems([
    user(1),
    tool(2, { isDone: false, name: 'file_read', verb: 'Read', object: 'a.md' }),
    tool(3, { isDone: false, name: 'grep', verb: 'Read', object: 'needle' }),
  ], {
    deferTrailingToolSummary: true,
    ensureLiveActivity: true,
    liveTurnId: 'turn-parallel',
  });

  assert.deepEqual(projected.map((item) => item.kind), ['msg', 'activity_summary']);
  assert.equal(projected[1].runningToolCount, 2);
  assert.equal(projected[1].title, '正在运行 2 个工具');
});

run('assistant 文本分隔后的下一批工具使用新的稳定活动段 key', () => {
  const projected = projectCollapsedTranscriptItems([
    user(1),
    tool(2, { name: 'file_read', verb: 'Read', object: 'a.md' }),
    assistant(3, '先汇报第一批', 3000, { streaming: true }),
    tool(4, { isDone: false, name: 'bash', verb: 'Ran', object: 'pnpm test' }),
  ], {
    deferTrailingToolSummary: true,
    ensureLiveActivity: true,
    liveTurnId: 'turn-bursts',
  });

  assert.deepEqual(projected.map((item) => item.kind), [
    'msg',
    'activity_summary',
    'msg',
    'activity_summary',
  ]);
  assert.equal(projected[1].id, 'activity:turn:turn-bursts:0');
  assert.equal(projected[1].mode, 'tools');
  assert.equal(projected[3].id, 'activity:turn:turn-bursts:1');
  assert.equal(projected[3].mode, 'live');
});

run('final assistant text 加 task_complete 时保留 final 并折叠前序活动', () => {
  const projected = projectCollapsedTranscriptItems([
    user(1, 'implement'),
    assistant(2, 'I will inspect first'),
    tool(3, { verb: 'Read', object: 'src/a.js', name: 'file_read' }),
    tool(4, { verb: 'Edited', object: 'src/a.js', name: 'file_edit' }),
    assistant(5, 'Final answer kept'),
    taskComplete(6, 'all done'),
  ]);

  assert.deepEqual(projected.map((item) => item.kind), ['msg', 'activity_summary', 'msg', 'completion_summary']);
  assert.equal(projected[1].mode, 'processed');
  assert.match(projected[1].title, /^已处理 /);
  assert.deepEqual(projected[1].coveredItemIds, [2, 3, 4]);
  assert.equal(projected[1].collapsedItems.length, 3);
  assert.equal(projected[2].content, 'Final answer kept');
  assert.equal(projected[3].title, '总结：all done');
  assert.equal(projected.some((item) => item.kind === 'tool' && item.tool?.isTaskComplete), false);
});

run('蜂群通知穿插完成活动时总耗时只显示一次且通知正文保持可见', () => {
  const activity = [assistant(2, 'inspect'), tool(4), assistant(7, 'checking'), tool(9)]
    .map((item) => ({ ...item, turnDurationMs: 1320000 }));
  const notices = [
    interAgentNotice(3), interAgentNotice(5, 'NEW_TASK'),
    interAgentNotice(6, 'FINAL_ANSWER', 'completed'), interAgentNotice(8, 'FINAL_ANSWER', 'errored'),
  ];
  const prefix = [user(1), activity[0], notices[0], activity[1], notices[1], notices[2], activity[2], notices[3], activity[3]];
  // 普通最终答复、task_complete、有后续系统提示的 completion 分支共用此约束。
  for (const ending of [
    [assistant(10, 'final')],
    [assistant(10, 'final'), taskComplete(11)],
    [taskComplete(11)],
    [assistant(10, 'final'), taskComplete(11), { kind: 'msg', id: 12, role: 'system', content: 'notice' }],
  ]) {
    const input = [...prefix, ...ending];
    const before = JSON.stringify(input);
    const projected = projectCollapsedTranscriptItems(input);
    const summaries = projected.filter((item) => item.mode === 'processed');
    assert.equal(summaries.length, 1);
    assert.equal(summaries[0].title, '已处理 22m 0s');
    assert.deepEqual(summaries[0].coveredItemIds, [2, 4, 7, 9]);
    assert.deepEqual(summaries[0].collapsedItems, activity);
    assert.equal(projected[1], summaries[0]);
    assert.deepEqual(projected.filter((item) => item.metadata?.inter_agent), notices);
    assert.equal(JSON.stringify(input), before);
  }
});

run('蜂群通知不跨越图片、普通系统行或真实用户回合合并摘要', () => {
  const imageTool = tool(6);
  imageTool.tool.attachments = [{ kind: 'image', mime_type: 'image/png', url: '/image.png' }];
  for (const boundary of [
    imageTool,
    { kind: 'msg', id: 6, role: 'system', content: '/root/worker 发来消息' },
    user(6, 'next turn'),
  ]) {
    const projected = projectCollapsedTranscriptItems([
      user(1), tool(2), interAgentNotice(3), tool(4), assistant(5, 'first part'),
      boundary, tool(7), interAgentNotice(8), tool(9), assistant(10, 'final'),
    ]);
    const summaries = projected.filter((item) => item.mode === 'processed');
    assert.equal(summaries.length, 2);
    assert.deepEqual(summaries[0].coveredItemIds, boundary.role === 'user' ? [2, 4] : [2, 4, 5]);
    assert.deepEqual(summaries[1].coveredItemIds, [7, 9]);
    assert.equal(projected.some((item) => item.id === 6 || item.kind === 'media_group'), true);
  }
});

run('运行中及关闭自动折叠时蜂群通知保留原有活动顺序', () => {
  const items = [user(1), tool(2), interAgentNotice(3), tool(4), interAgentNotice(5), tool(6, { isDone: false })];
  const live = projectCollapsedTranscriptItems(items, { deferTrailingToolSummary: true });
  assert.equal(live.some((item) => item.mode === 'processed'), false);
  assert.equal(live.at(-1).mode, 'live');
  const expanded = projectCollapsedTranscriptItems(items, { messageAutoCollapse: false });
  assert.deepEqual(expanded, items);
  const noticesOnly = [user(1), interAgentNotice(2), interAgentNotice(3), assistant(4, 'final')];
  assert.deepEqual(projectCollapsedTranscriptItems(noticesOnly), noticesOnly);
});

run('final assistant text 前的 AskUserQuestion 卡片不折叠进已处理', () => {
  const projected = projectCollapsedTranscriptItems([
    user(1, 'implement'),
    assistant(2, 'I will inspect first'),
    tool(3, { verb: 'Read', object: 'src/a.js', name: 'file_read' }),
    askQuestionTool(4),
    tool(5, { verb: 'Edited', object: 'src/a.js', name: 'file_edit' }),
    assistant(6, 'Final answer kept'),
  ]);

  assert.deepEqual(projected.map((item) => item.kind), ['msg', 'activity_summary', 'tool', 'msg']);
  assert.equal(projected[1].mode, 'processed');
  assert.deepEqual(projected[1].coveredItemIds, [2, 3, 5]);
  assert.equal(projected[2].tool.tool, 'AskUserQuestion');
  assert.equal(projected[2].tool.askUserQuestionResult.items.length, 2);
  assert.equal(projected[3].content, 'Final answer kept');
  assert.equal(projected[1].collapsedItems.some((item) => item.id === 4), false);
});

run('task_complete 前的 AskUserQuestion 卡片不折叠进已处理', () => {
  const projected = projectCollapsedTranscriptItems([
    user(1, 'implement'),
    assistant(2, 'I will inspect first'),
    tool(3, { verb: 'Read', object: 'src/a.js', name: 'file_read' }),
    askQuestionTool(4),
    tool(5, { verb: 'Edited', object: 'src/a.js', name: 'file_edit' }),
    assistant(6, 'Final answer kept'),
    taskComplete(7, 'all done'),
  ]);

  assert.deepEqual(projected.map((item) => item.kind), ['msg', 'activity_summary', 'tool', 'msg', 'completion_summary']);
  assert.equal(projected[1].mode, 'processed');
  assert.deepEqual(projected[1].coveredItemIds, [2, 3, 5]);
  assert.equal(projected[2].tool.tool, 'AskUserQuestion');
  assert.equal(projected[2].tool.askUserQuestionResult.items.length, 2);
  assert.equal(projected[3].content, 'Final answer kept');
  assert.equal(projected[4].title, '总结：all done');
  assert.equal(projected[1].collapsedItems.some((item) => item.id === 4), false);
});

run('无 final assistant 时 AskUserQuestion 卡片也不折叠进已处理', () => {
  const projected = projectCollapsedTranscriptItems([
    user(1, 'implement'),
    tool(2, { verb: 'Read', object: 'src/a.js', name: 'file_read' }),
    askQuestionTool(3),
    tool(4, { verb: 'Edited', object: 'src/a.js', name: 'file_edit' }),
    taskComplete(5, 'all done'),
  ]);

  assert.deepEqual(projected.map((item) => item.kind), ['msg', 'activity_summary', 'tool', 'completion_summary']);
  assert.equal(projected[1].mode, 'processed');
  assert.deepEqual(projected[1].coveredItemIds, [2, 4]);
  assert.equal(projected[2].tool.tool, 'AskUserQuestion');
  assert.equal(projected[3].title, '总结：all done');
  assert.equal(projected[1].collapsedItems.some((item) => item.id === 3), false);
});

run('连续问答与蜂群通知共用一条整回合耗时摘要且问答结果独立可见', () => {
  const questions = [askQuestionTool(3), askQuestionTool(6), askQuestionTool(8)];
  questions[1].tool.success = false;
  questions[1].tool.askUserQuestionResult = { cancelled: true, items: [] };
  questions[2].tool.askUserQuestionResult = { interjected: true, items: [] };
  for (const name of ['AskUserQuestion', '', 'renamed_question']) {
    questions.forEach((item) => {
      item.tool.tool = name;
      item.tool.toolCallId = `question-${item.id}`;
    });
    const activity = [assistant(2, 'inspect'), tool(4), assistant(7, 'continue'), tool(9)]
      .map((item) => ({ ...item, turnDurationMs: 54027000 }));
    const notice = interAgentNotice(5);
    const prefix = [user(1), activity[0], questions[0], activity[1], notice,
      questions[1], activity[2], questions[2], activity[3]];
    for (const ending of [
      [assistant(10, 'final')],
      [assistant(10, 'final'), taskComplete(11)],
      [taskComplete(11)],
      [assistant(10, 'final'), taskComplete(11), { kind: 'msg', id: 12, role: 'system', content: 'notice' }],
    ]) {
      const input = [...prefix, ...ending];
      const before = structuredClone(input);
      const projected = projectCollapsedTranscriptItems(input);
      const summaries = projected.filter((item) => item.mode === 'processed');
      assert.equal(summaries.length, 1);
      assert.equal(summaries[0].title, '已处理 900m 27s');
      assert.deepEqual(summaries[0].coveredItemIds, [2, 4, 7, 9]);
      assert.deepEqual(summaries[0].collapsedItems, activity);
      assert.deepEqual(projected.filter((item) => item.kind === 'tool'), questions);
      assert.deepEqual(projected.filter((item) => item.metadata?.inter_agent), [notice]);
      assert.equal(summaries[0].detailItems.some((item) => questions.includes(item)), false);
      assert.equal(projected[1], summaries[0]);
      assert.deepEqual(input, before);
    }
  }
});

run('连续问答的时间戳兜底只显示一次且不生成空摘要', () => {
  const questions = [askQuestionTool(3), askQuestionTool(5)];
  const projected = projectCollapsedTranscriptItems([
    user(1), tool(2), questions[0], tool(4), questions[1], tool(6), assistant(7, 'final'),
  ]);
  assert.deepEqual(projected.filter((item) => item.mode === 'processed').map((item) => item.title), ['已处理 5s']);
  const noActivity = [user(1), ...questions, assistant(7, 'final')];
  assert.deepEqual(projectCollapsedTranscriptItems(noActivity), noActivity);
});

run('运行中或关闭折叠的连续问答保持原有活动顺序', () => {
  const items = [user(1), tool(2), askQuestionTool(3), tool(4), askQuestionTool(5), tool(6, { isDone: false })];
  const live = projectCollapsedTranscriptItems(items, { deferTrailingToolSummary: true });
  assert.equal(live.some((item) => item.mode === 'processed'), false);
  assert.deepEqual(live.map((item) => item.id), [1, 'activity:tools:2', 3, 'activity:tools:4', 5, 'activity:tools:6']);
  assert.equal(live.at(-1).mode, 'live');
  assert.deepEqual(projectCollapsedTranscriptItems(items, { messageAutoCollapse: false }), items);
});

run('大折叠展开内容保留内部工具小折叠层级', () => {
  const projected = projectCollapsedTranscriptItems([
    user(1, 'implement'),
    assistant(2, 'I will inspect first'),
    tool(3, { verb: 'Read', object: 'src/a.js', name: 'file_read' }),
    tool(4, { verb: 'Read', object: 'src/b.js', name: 'file_read' }),
    assistant(5, 'I found the files'),
    tool(6, { verb: 'Created', object: 'src/c.js', name: 'file_write' }),
    assistant(7, 'Final answer kept'),
    taskComplete(8, 'all done'),
  ]);

  const processed = projected[1];
  assert.equal(processed.kind, 'activity_summary');
  assert.equal(processed.mode, 'processed');
  assert.deepEqual(processed.coveredItemIds, [2, 3, 4, 5, 6]);
  assert.deepEqual(
    processed.detailItems.map((item) => [item.kind, item.mode || item.role, item.title || item.content]),
    [
      ['msg', 'assistant', 'I will inspect first'],
      ['activity_summary', 'tools', '读取 2 个文件'],
      ['msg', 'assistant', 'I found the files'],
      ['activity_summary', 'tools', '已创建 1 个文件'],
    ],
  );
  assert.deepEqual(processed.detailItems[1].coveredItemIds, [3, 4]);
  assert.deepEqual(processed.detailItems[1].collapsedItems.map((item) => item.id), [3, 4]);
  assert.deepEqual(processed.collapsedItems.map((item) => item.id), [2, 3, 4, 5, 6]);
});

run('live complete 到达时保留前一条 streaming assistant 文本', () => {
  const projected = projectCollapsedTranscriptItems([
    user(1, 'implement'),
    tool(2, { verb: 'Read', object: 'src/a.js', name: 'file_read' }),
    assistant(3, 'Final answer still visible while streaming flag remains', 3000, { streaming: true }),
    taskComplete(4, 'all done'),
  ], { deferTrailingToolSummary: true });

  assert.deepEqual(projected.map((item) => item.kind), ['msg', 'activity_summary', 'msg', 'completion_summary']);
  assert.equal(projected[1].mode, 'processed');
  assert.deepEqual(projected[1].coveredItemIds, [2]);
  assert.equal(projected[2].content, 'Final answer still visible while streaming flag remains');
  assert.equal(projected[2].streaming, true);
  assert.equal(projected[3].title, '总结：all done');
});

run('live complete 摘要形态到达时保留前一条 streaming assistant 文本', () => {
  const projected = projectCollapsedTranscriptItems([
    user(1, 'implement'),
    tool(2, { verb: 'Read', object: 'src/a.js', name: 'file_read' }),
    assistant(3, 'Final answer still visible', 3000, { streaming: true }),
    completeSummaryTool(4, 'all done'),
  ], { deferTrailingToolSummary: true });

  assert.deepEqual(projected.map((item) => item.kind), ['msg', 'activity_summary', 'msg', 'completion_summary']);
  assert.equal(projected[1].mode, 'processed');
  assert.deepEqual(projected[1].coveredItemIds, [2]);
  assert.equal(projected[2].content, 'Final answer still visible');
  assert.equal(projected[3].title, '总结：all done');
});

run('没有 final assistant text 时 task_complete 保留可展开处理摘要', () => {
  const projected = projectCollapsedTranscriptItems([
    user(1),
    tool(2, { verb: 'Read', object: 'src/a.js', name: 'file_read' }),
    taskComplete(3, 'done'),
  ]);

  assert.deepEqual(projected.map((item) => item.kind), ['msg', 'activity_summary', 'completion_summary']);
  assert.equal(projected[1].mode, 'processed');
  assert.equal(projected[1].title, '已处理 1s');
  assert.deepEqual(projected[1].coveredItemIds, [2]);
  assert.equal(projected[2].title, '总结：done');
  assert.equal(projected.some((item) => item.kind === 'tool' && item.tool?.isTaskComplete), false);
});

run('task_complete markdown 摘要保留原文给渲染层', () => {
  const summary = '**完成**\n\n- `README.md`\n- docs 已更新';
  const completed = taskComplete(2, summary);
  completed.messageId = 'done-2';
  const projected = projectCollapsedTranscriptItems([
    user(1),
    completed,
  ]);

  assert.equal(projected[1].kind, 'completion_summary');
  assert.equal(projected[1].messageId, 'done-2');
  assert.notEqual(projected[1].messageId, projected[1].id);
  assert.equal(projected[1].summary, summary);
  assert.equal(projected[1].title, '总结：**完成** - `README.md` - docs 已更新');
});

// 场景:新版 task_complete 带「下一步」框(metadata.wrap_up),工具输出是写给模型的回执。
// 期望:折叠方式不变(最终消息 + 完成总结);完成总结带上规范化的 wrapUp 供框使用;
// summary 指标缺失时用 wrap_up.recap,绝不把「Shown in the next-step box.」当总结显示。
run('task_complete 下一步框:完成总结带 wrapUp,回执不当总结显示', () => {
  const completed = taskComplete(3, 'task');
  completed.messageId = 'done-3';
  completed.tool.output = 'Shown in the next-step box.';
  completed.tool.metadata = {
    wrap_up: { recap: '修好了,还没提交。', box: true, ask: '现在提交吗?', actions: [{ label: '提交' }, { label: '先不提交' }] },
  };
  const projected = projectCollapsedTranscriptItems([user(1), assistant(2, 'Final answer kept'), completed]);

  assert.deepEqual(projected.map((item) => item.kind), ['msg', 'msg', 'completion_summary']);
  assert.equal(projected[2].summary, '修好了,还没提交。');
  assert.deepEqual(projected[2].wrapUp, {
    recap: '修好了,还没提交。', box: true, ask: '现在提交吗?', actions: ['提交', '先不提交'], blocked: false,
  });

  const receiptOnly = taskComplete(5, 'task');
  receiptOnly.tool.output = 'Nothing is pending, so no box is drawn.';
  receiptOnly.tool.metadata = { wrap_up: {} };
  const fallback = projectCollapsedTranscriptItems([user(4), receiptOnly]);
  assert.equal(fallback[1].summary, '已完成');
  assert.equal(fallback[1].wrapUp.box, false);

  // 旧会话没有 wrap_up:wrapUp 为 null,其余行为不变。
  const legacy = projectCollapsedTranscriptItems([user(6), taskComplete(7, 'all done')]);
  assert.equal(legacy[1].wrapUp, null);
  assert.equal(legacy[1].summary, 'all done');
});

run('complete task 摘要形态不计入工具并显示 summary metric', () => {
  const projected = projectCollapsedTranscriptItems([
    user(1),
    tool(2, { verb: 'Read', object: 'src/a.js', name: 'file_read' }),
    completeSummaryTool(3, '创建helloworld.txt文件，内容为helloworld'),
  ]);

  assert.deepEqual(projected.map((item) => item.kind), ['msg', 'activity_summary', 'completion_summary']);
  assert.equal(projected[1].mode, 'processed');
  assert.equal(projected[1].title, '已处理 1s');
  assert.equal(projected[2].title, '总结：创建helloworld.txt文件，内容为helloworld');
});

run('task_complete 的 tool_call 和 tool_result 包装行不会在 live 投影中露出', () => {
  const projected = projectCollapsedTranscriptItems([
    user(1),
    tool(2, { verb: 'Read', object: 'answers.md', name: 'file_read' }),
    assistant(3, 'Final answer'),
    {
      kind: 'msg',
      id: 4,
      role: 'tool_call',
      content: '[Tool: task_complete] {"summary":"created files"}',
      ts: 4000,
    },
    taskComplete(5, 'created files'),
    {
      kind: 'msg',
      id: 6,
      role: 'tool_result',
      content: 'created files',
      ts: 6000,
    },
  ], { deferTrailingToolSummary: true });

  assert.deepEqual(projected.map((item) => item.kind), ['msg', 'activity_summary', 'msg', 'completion_summary']);
  assert.equal(projected[1].title, '已处理 3s');
  assert.equal(projected[2].content, 'Final answer');
  assert.equal(projected[3].title, '总结：created files');
  assert.equal(projected.some((item) => item.role === 'tool_call' || item.role === 'tool_result'), false);
});

run('失败工具折叠后外层不显示失败但 expanded 数据保留输出', () => {
  const projected = projectCollapsedTranscriptItems([
    user(1),
    tool(2, {
      name: 'bash',
      verb: 'Ran',
      object: 'bad command',
      success: false,
    }),
    assistant(3, 'retried'),
  ], { deferTrailingToolSummary: true });

  assert.equal(projected[1].kind, 'activity_summary');
  assert.doesNotMatch(projected[1].title, /失败|错误|failed|error/i);
  assert.equal(projected[1].collapsedItems[0].tool.success, false);
  assert.match(projected[1].collapsedItems[0].tool.output, /stderr details/);
});

run('完成态最后一项是 assistant 文本时保留可展开处理摘要和最终文本', () => {
  const projected = projectCollapsedTranscriptItems([
    user(1),
    assistant(2, 'I will inspect'),
    tool(3, { verb: 'Read', object: 'a.md', name: 'file_read' }),
    assistant(4, 'Final visible answer'),
  ]);

  assert.deepEqual(projected.map((item) => item.kind), ['msg', 'activity_summary', 'msg']);
  assert.equal(projected[1].mode, 'processed');
  assert.deepEqual(projected[1].coveredItemIds, [2, 3]);
  assert.equal(projected[2].content, 'Final visible answer');
});

run('同一 raw history 多次投影得到相同可见结构', () => {
  const history = [
    user(1),
    tool(2, { verb: 'Created', object: 'a.txt', name: 'file_write' }),
    assistant(3, 'final'),
    taskComplete(4, 'done'),
  ];
  const reloaded = JSON.parse(JSON.stringify(history));

  const first = projectCollapsedTranscriptItems(history);
  const second = projectCollapsedTranscriptItems(reloaded);

  assert.deepEqual(
    first.map((item) => [item.kind, item.mode || item.role || item.tool?.tool, item.title || item.content || '']),
    second.map((item) => [item.kind, item.mode || item.role || item.tool?.tool, item.title || item.content || '']),
  );
});

// ── 图像工具不被活动折叠吞掉 ─────────────────────────────────────
// 结果带可渲染图片附件的工具项在分桶前被抽成 media_group 顶层项,前后的普通
// 工具各自折叠成一段。
function imageTool(id, {
  name = 'show_image',
  count = 1,
  withUrl = true,
  isDone = true,
  ts = id * 1000,
  messageId = '',
} = {}) {
  const attachments = Array.from({ length: count }, (_, i) => ({
    id: `att-${id}-${i}`,
    type: 'image',
    kind: 'image',
    name: `shot-${id}-${i}.png`,
    mime_type: 'image/png',
    blob_url: withUrl ? `/api/attachments/att-${id}-${i}` : '',
  }));
  return {
    kind: 'tool',
    id,
    ts,
    messageId,
    tool: {
      isDone,
      success: true,
      tool: name,
      summary: { verb: 'Viewed', object: `shot-${id}.png`, metrics: [] },
      output: '',
      hunks: [],
      attachments,
    },
  };
}

run('第 4 个工具产图时前后各自折叠,图像行留在顶层', () => {
  // 触发场景:一个回合连续 7 个工具,第 4 个是读图/产图工具。
  // 期望行为:1-3 折成一条 activity_summary,第 4 个变成 media_group 顶层行,
  // 5-7 再折成另一条 —— 而不是 1 到 7 全挤进同一条折叠行。
  const projected = projectCollapsedTranscriptItems([
    user(1),
    tool(2), tool(3), tool(4),
    imageTool(5),
    tool(6), tool(7), tool(8),
    assistant(9, '看完了'),
  ]);

  assert.deepEqual(
    projected.map((item) => item.kind),
    ['msg', 'activity_summary', 'media_group', 'activity_summary', 'msg'],
  );
  assert.deepEqual(projected[1].coveredItemIds, [2, 3, 4]);
  assert.deepEqual(projected[2].coveredItemIds, [5]);
  assert.deepEqual(projected[3].coveredItemIds, [6, 7, 8]);
});

run('相邻图像工具合并成一行,非相邻的分成两行', () => {
  // 触发场景:并行两次截图(相邻)+ 中间隔了普通工具的第三次截图。
  // 期望行为:前两次合并成「已查看 2 张图像」,第三次单独一行;标题里的张数
  // 数的是图片数而不是工具数。
  const projected = projectCollapsedTranscriptItems([
    user(1),
    imageTool(2), imageTool(3),
    tool(4),
    imageTool(5, { count: 2 }),
    assistant(6, '完成'),
  ]);

  assert.deepEqual(
    projected.map((item) => item.kind),
    ['msg', 'media_group', 'activity_summary', 'media_group', 'msg'],
  );
  assert.equal(projected[1].title, '已查看 2 张图像');
  assert.equal(projected[1].attachments.length, 2);
  assert.equal(projected[3].title, '已查看 2 张图像');
  assert.deepEqual(projected[3].coveredItemIds, [5]);
});

run('图片附件没有可渲染 URL 时仍留在折叠摘要里', () => {
  // 触发场景:附件元数据到了但 blob_url 还是空(落盘失败 / 老数据)。
  // 期望行为:不提出来 —— 提出来只会是一条点不开的空图像行。
  const projected = projectCollapsedTranscriptItems([
    user(1),
    tool(2),
    imageTool(3, { withUrl: false }),
    assistant(4, '完成'),
  ]);

  assert.deepEqual(projected.map((item) => item.kind), ['msg', 'activity_summary', 'msg']);
  assert.deepEqual(projected[1].coveredItemIds, [2, 3]);
});

run('回合结束后图像行不被「已处理」历史折叠吞掉', () => {
  // 回归测试:走 task_complete 的回合会把最终 assistant 之前的一切压成一条
  // 「已处理 Xs」。图像行必须从中提出来常驻,否则回滚看历史时图又没了。
  const projected = projectCollapsedTranscriptItems([
    user(1),
    tool(2),
    imageTool(3),
    tool(4),
    assistant(5, '最终结论'),
    taskComplete(6, '完成'),
  ]);

  const kinds = projected.map((item) => item.kind);
  assert.ok(kinds.includes('media_group'), `media_group 应常驻,实际:${kinds.join(',')}`);
  assert.deepEqual(kinds, ['msg', 'activity_summary', 'media_group', 'activity_summary', 'msg', 'completion_summary']);
  assert.equal(projected[1].mode, 'processed');
});

run('图像行 id 优先用持久化 messageId', () => {
  // 触发场景:用户手动收起图像行后,transcript_replace 重建了 item id。
  // 期望行为:key 跟着 messageId 走,收起状态不会因为重建而被弹开。
  const grouped = __test__.groupMediaTools([imageTool(2, { messageId: 'm-42' })]);
  assert.equal(grouped.length, 1);
  assert.equal(grouped[0].id, 'media:message:m-42');

  const anonymous = __test__.groupMediaTools([imageTool(3)]);
  assert.equal(anonymous[0].id, 'media:item:3');
});

run('同一张图读两次,两行图像的 id 不相同', () => {
  // 触发场景:会话里先后两次读同一张图。工具结果没有时间戳,服务端的 messageId 是正文的
  // 哈希,两次完全相同,只有 tool call id 不同。
  // 回归表现:两行 id 相同(也就是 React key 相同),列表前面一有变化,前一行就漏在页面上,
  // 从它点开的图片查看层放大、关闭都没反应,只能在开发者工具里删掉。
  const read = (id, toolCallId) => {
    const item = imageTool(id, { messageId: 'same-hash' });
    item.tool.toolCallId = toolCallId;
    return item;
  };
  const ids = (items) => projectCollapsedTranscriptItems(items)
    .filter((item) => item.kind === 'media_group').map((item) => item.id);
  const before = ids([
    user(1), read(2, 'call-a'), assistant(3, '看完了'),
    user(4), read(5, 'call-b'), assistant(6, '还是那张图'),
  ]);
  assert.equal(before.length, 2);
  assert.notEqual(before[0], before[1]);
  // 记录重建后 item id 全换,图像行的 id 仍要不变(用户收起的行不能被弹开)。
  assert.deepEqual(ids([
    user(11), read(12, 'call-a'), assistant(13, '看完了'),
    user(14), read(15, 'call-b'), assistant(16, '还是那张图'),
  ]), before);
});

run('task_complete 与 AskUserQuestion 即使带图也不改走图像行', () => {
  // 期望行为:这两类工具项各有自己的顶层渲染(completion_summary / 提问组件),
  // 被 media_group 抢走会让它们的专属 UI 消失。
  const completion = taskComplete(2, '完成');
  completion.tool.attachments = [{
    type: 'image', name: 'x.png', mime_type: 'image/png', blob_url: '/api/attachments/x',
  }];
  assert.equal(__test__.isMediaToolItem(completion), false);
});
