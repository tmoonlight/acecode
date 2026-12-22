// 确认框里的动作名与后台给模型的指令一一对应。漏一个,用户在确认框里看到的就是英文代号。
import assert from 'node:assert/strict';
import fs from 'node:fs';
import { DOCUMENT_ACTIONS } from './permissionToolPreview.js';

const actionsIn = (file) => fs.readFileSync(new URL(`../../../src/adapters/documents/${file}`, import.meta.url), 'utf8')
  .match(/properties\["action"\] = [^;]*"enum", \{([^}]*)\}/)[1].match(/\w+/g).sort();

assert.deepEqual(Object.keys(DOCUMENT_ACTIONS.docx_edit).sort(), actionsIn('word_edit.cpp'));
assert.deepEqual(Object.keys(DOCUMENT_ACTIONS.xlsx_edit).sort(), actionsIn('sheet_edit.cpp'));

// 场景:「让 AI 改」。期望:后台说明里写的每种指令,前端都认得,反过来也一样。漏一个,AI 照说明回答也会被说成格式不对。
const daemon = fs.readFileSync(new URL('../../../src/host/session_host/document_edit_suggestion.cpp', import.meta.url), 'utf8');
const page = fs.readFileSync(new URL('./documents/documentAi.js', import.meta.url), 'utf8');
const named = (text, pattern) => [...new Set([...text.matchAll(pattern)].map((match) => match[1]))].sort();
const [wordHelp, sheetHelp] = daemon.split('kSheetInstructions =');
const [wordPage, sheetPage] = page.split('export function sheetRequest');
for (const [help, code] of [[wordHelp, wordPage], [sheetHelp.split('namespace')[0], sheetPage]]) {
  assert.deepEqual(named(help, /\\"action\\":\\"(\w+)/g), named(code, /action === '(\w+)'/g));
}

console.log('[pass] every document edit the model can ask for is named in the confirmation');
