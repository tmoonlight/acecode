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

run('selection toolbar keeps the exact quote and annotation contract', () => {
  const popover = source('components/SelectionActionPopover.jsx');
  const quoteIndex = popover.indexOf('<span>引用</span>');
  const annotationIndex = popover.lastIndexOf('<span>批注</span>');
  assert.ok(quoteIndex >= 0);
  assert.ok(annotationIndex > quoteIndex);
  // 用户 2026-12-22 的要求:选中内容之后只有这两种操作,到处都叫这两个名字。
  assert.equal((popover.slice(quoteIndex).match(/<span>[^<{]+<\/span>/g) || []).length, 2);
  assert.match(popover, /role="toolbar" aria-label="选中文本操作"/);
  assert.match(popover, /event\.key === 'Enter' && !event\.shiftKey/);
  assert.match(popover, /isDismissShortcut\(event\)/);
  assert.match(popover, /maxLength=\{MAX_SELECTION_ANNOTATION_CHARS\}/);
  assert.match(popover, /document\.addEventListener\('pointerdown'/);
});

// 场景:文字、网页、幻灯片、Word、Excel、内嵌浏览器的浮动条和右键菜单。
// 期望:放进输入框叫「引用」,写要求叫「批注」;没有「发到侧边对话」。回归:同一件事曾有五种叫法。
run('every preview names quoting and annotating the same way', () => {
  for (const file of fs.readdirSync(srcRoot, { recursive: true })) {
    if (!/\.jsx?$/.test(file) || /\.test\.js$|i18n/.test(file)) continue;
    assert.doesNotMatch(source(file),
      /引用到聊天|添加到聊天|添加到会话|加入对话|发到侧边|向 AI 提要求|'AI 编辑'|>AI 编辑</, file);
  }
});

run('ChatView scopes preview decorations to transcript and composer contexts', () => {
  const chat = source('components/ChatView.jsx');
  assert.match(chat, /selectionContextsFromTranscriptItems\(rawItems\)/);
  // 面板拉出成独立窗口后输入框还在主窗口,那边用主窗口交过来的批注。
  assert.match(chat, /\[\.\.\.sentSelectionContexts, \.\.\.\(panelWindowRole === 'panel' \? pinnedSelections : composerContexts\)\]/);
  assert.match(chat, /selectionAnnotationPresentationMap\(previewSelectionContexts\)/);
  assert.match(chat, /annotationPresentations:\s*selectionAnnotationPresentations/);
  assert.match(chat, /annotationPresentations=\{selectionAnnotationPresentations\}/);
  assert.match(chat, /selectionContexts=\{previewSelectionContexts\}/);
  assert.match(chat, /upsertSelectionContext\(items, pinned\)/);
  assert.match(chat, /clearPreviewSelection\(\)/);
  assert.match(chat, /<SelectionActionPopover/);
  assert.match(chat, /target\?\.closest\?\.\(SELECTION_PREVIEW_SELECTOR\)/);
  assert.match(chat, /if \(!event\.shiftKey \|\| !target\?\.closest\?\.\(SELECTION_PREVIEW_SELECTOR\) \|\| target\.closest\('\[data-ace-own-selection\]'\)\) return/);
});

run('file previews expose precise source offsets and both supported decoration surfaces', () => {
  const preview = source('components/FilePreviewContent.jsx');
  assert.match(preview, /data-source-line=/);
  assert.match(preview, /data-source-start=/);
  assert.match(preview, /data-source-length=/);
  assert.match(preview, /data-selection-source-revision/);
  assert.match(preview, /selectionSourceContentRevision\(previewText\)/);
  const contexts = source('lib/selectionChatContext.js');
  assert.match(contexts, /getAttribute\('data-selection-source-revision'\)/);
  assert.equal((preview.match(/<SelectionAnnotationOverlay/g) || []).length, 2);
  assert.match(preview, /className="h-full overflow-auto ace-md ace-side-markdown-preview"/);
  assert.match(preview, /className="h-full overflow-auto text-\[11px\] ace-preview"/);
  assert.match(preview, /rendered[\s\S]*managedDecorations=\{editing\}/);
  const styles = source('styles/globals.css');
  assert.match(styles, /\.ace-preview,\s*\.ace-side-markdown-preview\s*\{[^}]*user-select:\s*text;/s);
});

run('composer and sent selection cards share passage numbers and grouped annotation content', () => {
  const input = source('components/InputBar.jsx');
  const sent = source('components/AttachmentStrip.jsx');
  const badge = source('components/SelectionAnnotationBadge.jsx');
  const styles = source('styles/globals.css');
  assert.match(input, /number=\{presentation\.annotationNumber\}/);
  assert.match(input, /annotations=\{presentation\.annotations\}/);
  assert.match(sent, /number=\{presentation\.annotationNumber\}/);
  assert.match(sent, /annotations=\{presentation\.annotations\}/);
  assert.match(badge, /data-annotation-number=\{annotationNumber\}/);
  assert.match(badge, /onMouseEnter=\{showTooltip\}/);
  assert.match(badge, /onFocus=\{showTooltip\}/);
  assert.match(badge, /createPortal\(/);
  assert.match(badge, /\{annotation\.text\}/);
  assert.match(styles, /\.ace-selection-annotation-tooltip\s*\{[^}]*position:\s*fixed;/s);
});

run('plain references get source marks while only annotated groups get bubbles', () => {
  const overlay = source('components/SelectionAnnotationOverlay.jsx');
  const decorations = source('lib/selectionSourceDecorations.js');
  const contexts = source('lib/selectionChatContext.js');
  const styles = source('styles/globals.css');
  assert.match(decorations, /SELECTION_REFERENCE_MARK_CLASS/);
  assert.match(decorations, /dataset\.selectionAnnotated = annotated/);
  assert.match(decorations, /selectionContextsForContentRevision\(contexts, contentRevision\)/);
  assert.match(decorations, /storedRevision === currentRevision/);
  assert.match(overlay, /contentRevision/);
  assert.match(contexts, /group\.annotationNumber = annotationNumber/);
  assert.match(overlay, /if \(!group\.annotations\?\.length \|\| !group\.annotationNumber\) continue/);
  assert.match(overlay, /selectionAnnotationBubbleLeft\(rect, frameRect\)/);
  assert.match(overlay, /const staleStart = Math\.max\(STALE_TOP, previousTop \+ BUBBLE_GAP\)/);
  assert.match(styles, /\.ace-selection-reference-mark\[data-selection-annotated="true"\]/);
  assert.match(styles, /\[data-theme="dark"\] \.ace-selection-reference-mark\[data-selection-annotated="true"\]/);
  assert.match(styles, /\.ace-selection-annotation-bubble-tooltip\s*\{[^}]*left: calc\(100% \+ 9px\)/s);
});

console.log('selectionAnnotationsArchitecture tests passed');
