// 确认框里的动作名与后台给模型的指令一一对应。漏一个,用户在确认框里看到的就是英文代号。
import assert from 'node:assert/strict';
import fs from 'node:fs';
import { DOCUMENT_ACTIONS } from './permissionToolPreview.js';

const actionsIn = (file) => fs.readFileSync(new URL(`../../../src/adapters/documents/${file}`, import.meta.url), 'utf8')
  .match(/properties\["action"\] = [^;]*"enum", \{([^}]*)\}/)[1].match(/\w+/g).sort();

assert.deepEqual(Object.keys(DOCUMENT_ACTIONS.docx_edit).sort(), actionsIn('word_edit.cpp'));
assert.deepEqual(Object.keys(DOCUMENT_ACTIONS.xlsx_edit).sort(), actionsIn('sheet_edit.cpp'));

console.log('[pass] every document edit the model can ask for is named in the confirmation');
