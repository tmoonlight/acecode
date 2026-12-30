import assert from 'node:assert/strict';
import fs from 'node:fs';
import path from 'node:path';
import { fileURLToPath } from 'node:url';

const srcRoot = path.resolve(path.dirname(fileURLToPath(import.meta.url)), '..');

function source(relativePath) {
  return fs.readFileSync(path.join(srcRoot, relativePath), 'utf8').replace(/\r\n?/g, '\n');
}

function section(text, startMarker, endMarker) {
  const start = text.indexOf(startMarker);
  const end = text.indexOf(endMarker, start + startMarker.length);
  assert.ok(start >= 0 && end > start, `missing section ${startMarker}`);
  return text.slice(start, end);
}

function test(name, fn) {
  try {
    fn();
    console.log(`[pass] ${name}`);
  } catch (error) {
    console.error(`[fail] ${name}`);
    throw error;
  }
}

test('workspace new-task actions route to the shared lazy home entry point', () => {
  const app = source('App.jsx');
  const sidebar = source('components/Sidebar.jsx');
  const openFlow = section(
    sidebar,
    'const openNewTaskInWorkspace = useStableCallback(async (ws) => {',
    '\n  const onAddWorkspace = async',
  );

  assert.match(app, /onOpenHome=\{openHomeForWorkspace\}/);
  assert.match(openFlow, /onOpenHome\?\.\(ws, \{ composerFeedback: true \}\)/);
  assert.doesNotMatch(openFlow, /api\.create(?:Workspace)?Session|notifySessionListChanged/);
  assert.match(sidebar, /onNewSession=\{openNewTaskInWorkspace\}/);
  assert.doesNotMatch(sidebar, /createSessionInWorkspace|workspaceSessionCreationGuardRef|pendingWorkspaceSessionKeys/);
});

test('chat fork is single-flight and the originating message owns persistent loading feedback', () => {
  const chat = source('components/ChatView.jsx');
  const renderer = source('components/TranscriptItems.jsx');
  const message = source('components/Message.jsx');
  const styles = source('styles/globals.css');
  const forkFlow = section(
    chat,
    'const forkAndSwitch = useStableCallback(async (messageId, itemId) => {',
    '\n\n  useEffect(() => {',
  );

  assert.match(chat, /forkActionGuardRef = useRef\(createPendingActionGuard\(\)\)/);
  assert.match(
    forkFlow,
    /if \(!forkActionGuardRef\.current\.acquire\(FORK_ACTION_KEY\)\) return;\s*setForkingItemId\(sourceItemId\);/,
  );
  assert.ok(
    forkFlow.indexOf('.acquire(FORK_ACTION_KEY)') < forkFlow.indexOf('api.forkSession'),
    'fork guard must acquire before the API call',
  );
  assert.match(
    forkFlow,
    /finally \{\s*forkActionGuardRef\.current\.release\(FORK_ACTION_KEY\);\s*setForkingItemId/,
  );
  assert.match(
    chat,
    /action !== DESKTOP_CONTEXT_ACTIONS\.FORK_MESSAGE[\s\S]*forkAndSwitch\(target\.messageId, target\.itemId\)/,
  );
  assert.match(chat, /<TranscriptItems[\s\S]*?onFork=\{forkAndSwitch\}[\s\S]*?forkingItemId=\{forkingItemId\}/);
  assert.ok(
    (renderer.match(/forkPending=\{capabilities\.forkMessages && forkingItemId !== ''\}/g) || []).length >= 3,
    'shared message, completion-summary, and termination paths must disable fork actions while pending',
  );
  assert.ok(
    (renderer.match(/forkLoading=\{capabilities\.forkMessages/g) || []).length >= 3,
    'shared renderer must identify the loading message in every fork-owning path',
  );

  assert.match(message, /export function MessageActions\(/);
  assert.match(message, /if \(!messageId \|\| forkPending\) return;/);
  assert.match(message, /disabled=\{!messageId \|\| forkPending\}/);
  assert.match(message, /aria-busy=\{forkLoading \? 'true' : undefined\}/);
  assert.match(message, /forkLoading\s*\? <span className="ace-spinner w-3\.5 h-3\.5"/);
  assert.match(styles, /\.ace-msg-actions\[data-fork-loading="true"\]\s*\{\s*width: 54px;\s*opacity: 1;/);
  assert.match(
    styles,
    /\.ace-msg-actions button\[data-fork-loading="true"\]:disabled\s*\{[\s\S]*?cursor: wait;[\s\S]*?opacity: 1;/,
  );
});

test('completion summary reuses message actions with raw text and persisted fork identity', () => {
  const chat = source('components/ChatView.jsx');
  const renderer = source('components/TranscriptItems.jsx');
  const presentation = source('lib/transcriptItemPresentation.js');
  const completionBlock = section(
    renderer,
    'export function CompletionSummaryBlock({',
    '\n\nexport function TerminationNoticeBlock',
  );

  assert.match(renderer, /import \{ Message, MessageActions \} from '\.\/Message\.jsx';/);
  assert.match(completionBlock, /className="group [^"]*"/);
  assert.match(
    completionBlock,
    /<MessageActions[\s\S]*messageId=\{item\?\.messageId\}[\s\S]*getCopyText=\{\(\) => copyText \?\? summaryText\}[\s\S]*onFork=\{onFork\}/,
  );
  assert.match(completionBlock, /forkPending=\{forkPending\}/);
  assert.match(completionBlock, /forkLoading=\{forkLoading\}/);
  assert.match(presentation, /item\?\.kind === 'completion_summary'\) return completionSummaryText\(item\);/);
  assert.match(presentation, /isCompletionSummary \? 'assistant' : \(item\.role \|\| undefined\)/);
  assert.match(renderer, /<CompletionSummaryBlock[\s\S]*?copyText=\{directive\?\.copyText\}[\s\S]*?onFork=\{capabilities\.forkMessages \? forkRow : undefined\}/);
  assert.match(renderer, /transcriptRowAttrs\(item, \{ nested, canFork: capabilities\.forkMessages \}\)/);
  assert.match(chat, /<TranscriptItems[\s\S]*?onFork=\{forkAndSwitch\}/);
});
