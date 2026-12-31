import assert from 'node:assert/strict';
import {
  CLEAR_PREVIEW_SELECTION_EVENT,
  PREVIEW_SELECTOR,
  clearPreviewSelection,
  previewElementFromTarget,
  shouldClearPreviewSelectionOnMouseDown,
} from './inactiveSelection.js';

function run(name, fn) {
  try {
    fn();
    console.log(`[pass] ${name}`);
  } catch (error) {
    console.error(`[fail] ${name}`);
    throw error;
  }
}

function element({ inPreview = false } = {}) {
  return {
    nodeType: 1,
    closest(selector) {
      return inPreview && selector === PREVIEW_SELECTOR ? this : null;
    },
  };
}

run('previewElementFromTarget resolves element and text-node preview targets', () => {
  const preview = element({ inPreview: true });
  assert.equal(previewElementFromTarget(preview), preview);
  assert.equal(previewElementFromTarget({ nodeType: 3, parentElement: preview }), preview);
});

run('preview mousedown clears saved inactive selection state', () => {
  assert.equal(
    shouldClearPreviewSelectionOnMouseDown(
      { button: 0, target: element({ inPreview: true }) },
      { hasSavedRanges: true },
    ),
    true,
  );
});

run('preview mousedown clears a live selection anchored in the preview', () => {
  const preview = element({ inPreview: true });
  assert.equal(
    shouldClearPreviewSelectionOnMouseDown(
      { button: 0, target: preview },
      { selection: { rangeCount: 1, anchorNode: { nodeType: 3, parentElement: preview } } },
    ),
    true,
  );
});

run('outside and non-left preview clicks do not clear selection state', () => {
  assert.equal(
    shouldClearPreviewSelectionOnMouseDown(
      { button: 0, target: element({ inPreview: false }) },
      { hasSavedRanges: true },
    ),
    false,
  );
  assert.equal(
    shouldClearPreviewSelectionOnMouseDown(
      { button: 2, target: element({ inPreview: true }) },
      { hasSavedRanges: true },
    ),
    false,
  );
});

run('managed editors share one explicit clear-selection event', () => {
  assert.equal(CLEAR_PREVIEW_SELECTION_EVENT, 'acecode:clear-preview-selection');
});

// 场景:发送消息后清掉文件预览里选中的文字。拼音还没选字就用鼠标点发送时,页面选区是输入框的光标。
// 期望:输入框里的光标留着,别处(预览、对话正文)的选区照旧清掉,清除通知照发。
// 回归:光标被清掉,Slate 在合成没收尾时抛「there is no selection」,整页变成「界面出错了」。
run('clearing the preview selection leaves the caret of the message input alone', () => {
  const previousWindow = globalThis.window;
  const previousDocument = globalThis.document;
  const clearFrom = (closest) => {
    let removed = 0;
    let notified = 0;
    globalThis.document = { body: { querySelectorAll: () => [] }, querySelectorAll: () => [] };
    globalThis.window = {
      Event: class { constructor(type) { this.type = type; } },
      dispatchEvent: (event) => { if (event.type === CLEAR_PREVIEW_SELECTION_EVENT) notified += 1; },
      getSelection: () => ({
        anchorNode: { nodeType: 3, parentElement: { closest } },
        removeAllRanges: () => { removed += 1; },
      }),
    };
    clearPreviewSelection();
    return [removed, notified];
  };
  try {
    assert.deepEqual(clearFrom((selector) => (selector === '[data-ace-rich-composer]' ? {} : null)), [0, 1]);
    assert.deepEqual(clearFrom(() => null), [1, 1]);
  } finally {
    globalThis.window = previousWindow;
    globalThis.document = previousDocument;
  }
});
