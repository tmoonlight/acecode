// Word 和 Excel 里的「让 AI 改」:把选中的内容和要求交给模型,把它回的指令变成一次修改(documentStore.js 的 apply)。
// 指令的说明在 daemon 那边(document_edit_suggestion.cpp),两处要一起改。
import { MAX_SELECTION_CONTEXT_CHARS } from '../selectionChatContext.js';
import { describeSheetCells } from './documentContext.js';
import { editProblemMessage } from './editProblems.js';
import { parseSheetPlace, rangeName } from './sheetAddress.js';
import { rewriteParagraphs } from './wordEdits.js';

const CONTEXT_CHARS = 400;
const FORMATS = { bold: 'boolean', italic: 'boolean', underline: 'boolean', strike: 'boolean', size: 'number', color: 'string', font: 'string', align: 'string' };
const SHEET_FORMATS = { ...FORMATS, fill: 'string', wrap: 'boolean', number_format: 'string' };

const wrongAnswer = () => new Error('AI 的回复格式不对，请再试一次');
const isText = (value) => typeof value === 'string';

function parseAnswer(reply) {
  try {
    const { note, edits } = JSON.parse(String(reply).match(/\{[\s\S]*\}/)[0]);
    return { note: isText(note) ? note.trim() : '', edits: Array.isArray(edits) ? edits : [] };
  } catch {
    throw wrongAnswer();
  }
}

function formatOf(item, kinds) {
  const format = Object.fromEntries(Object.keys(kinds).filter((key) => typeof item[key] === kinds[key]).map((key) => [key, item[key]])); // eslint-disable-line valid-typeof
  if (!Object.keys(format).length) throw wrongAnswer();
  return format;
}

// picked 是选中的地方:{ first, last, selected, target }。selected 是只选了一段里的一部分时的 [从, 到],target 见 wordTarget。
export function wordRequest(content, { first, last, selected, target }) {
  const { paragraphs, styles = [] } = content;
  const beside = (number) => paragraphs[number - 1]?.text.slice(0, CONTEXT_CHARS);
  const styleName = (id) => styles.find((style) => style.id === id)?.name;
  const chosen = paragraphs.slice(first - 1, last);
  return {
    kind: 'word',
    size: chosen.reduce((total, { text }) => total + text.length, 0),
    content: {
      paragraphs: chosen.map(({ text, style }, at) => ({ paragraph: first + at, text, style: styleName(style) })),
      ...(selected && { selected: chosen[0].text.slice(...selected) }),
      before: beside(first - 1), after: beside(last + 1),
    },
    build(items) {
      const inside = (number) => Number.isInteger(number) && number >= first && number <= last;
      const edits = items.map((item) => {
        const { action, paragraph, after, text, style } = item ?? {};
        if (action === 'replace_selection' && selected && isText(text)) {
          const whole = chosen[0].text;
          return { action: 'set_text', paragraph: first, text: whole.slice(0, selected[0]) + text + whole.slice(selected[1]) };
        }
        if (action === 'set_text' && inside(paragraph) && isText(text)) return { action, paragraph, text };
        if (action === 'insert_paragraphs' && (inside(after) || after === first - 1) && isText(text)) return after ? { action, after, text } : { action, before: 1, text };
        if (action === 'delete_paragraphs' && inside(paragraph)) return { action, paragraph };
        if (action === 'set_style' && inside(paragraph) && isText(style)) return { action, paragraph, style };
        if (action === 'format' && (paragraph === undefined || inside(paragraph))) {
          return { action, ...(paragraph === undefined ? target : { paragraph }), ...formatOf(item, FORMATS) };
        }
        throw wrongAnswer();
      });
      // 选中的几个字是按原文找的,要在换掉文字之前改格式。
      const early = (edit) => edit.action === 'format';
      return rewriteParagraphs(content, first, last, [...edits.filter(early), ...edits.filter((edit) => !early(edit))]);
    },
  };
}

// 选区外面、range 里面有没有已经填了内容的格子。
const overwrites = (sheet, range, area) => Object.entries(sheet.rows).some(([row, line]) => row !== 'len' && row >= range.sri && row <= range.eri
  && Object.entries(line.cells).some(([column, { kind }]) => kind && column >= range.sci && column <= range.eci
    && !(row >= area.sri && row <= area.eri && column >= area.sci && column <= area.eci)));

export function sheetRequest(sheet, area) {
  const cells = describeSheetCells(sheet, area);
  return {
    kind: 'spreadsheet',
    size: cells.length,
    content: {
      sheet: sheet.name, selected: rangeName(area), cells: cells.split('\n'),
      ...(area.sri > 0 && { first_row: describeSheetCells(sheet, { ...area, sri: 0, eri: 0 }) }),
    },
    build(items) {
      const edits = items.map((item) => {
        const { action, cell, range, values } = item ?? {};
        if (action === 'format' && isText(range)) return { action, sheet: sheet.name, range, ...formatOf(item, SHEET_FORMATS) };
        const place = parseSheetPlace(`!${action === 'set_cells' ? cell : range}`)?.range;
        if (!place) throw wrongAnswer();
        if (action === 'set_cells' && Array.isArray(values) && values.length && values.every(Array.isArray)) {
          const filled = { ...place, eri: place.sri + values.length - 1, eci: place.sci + Math.max(...values.map((line) => line.length)) - 1 };
          if (overwrites(sheet, filled, area)) throw new Error('AI 想改选区外面已有的内容，没有执行');
          return { action, sheet: sheet.name, cell, values };
        }
        if (action === 'clear') {
          if (overwrites(sheet, place, area)) throw new Error('AI 想改选区外面已有的内容，没有执行');
          return { action, sheet: sheet.name, range };
        }
        throw wrongAnswer();
      });
      return {
        edits,
        place: rangeName(area),
        unchanged: ({ sheets }) => {
          const now = sheets.find(({ name }) => name === sheet.name);
          return !!now && describeSheetCells(now, area) === cells;
        },
      };
    },
  };
}

// 请求进行中时 store.ai 是 { request };改好之后 store.aiNote 是 AI 说自己改了什么。失败时抛出给用户看的原因。
export async function askDocumentAi(store, { kind, size, content, build }, request, sessionId = '') {
  if (size > MAX_SELECTION_CONTEXT_CHARS) throw new Error('选中的内容太多，请少选一些');
  const job = { request };
  Object.assign(store, { ai: job, aiNote: '' });
  store.emit();
  const current = () => store.ai === job && !store.disposed;
  try {
    const { text } = await store.api.suggestDocumentEdit({ session_id: sessionId || undefined, kind, content, request });
    if (!current()) return;
    const { note, edits } = parseAnswer(text);
    if (!edits.length) throw new Error(note || 'AI 没有给出修改');
    const op = build(edits);
    if (!op.unchanged(store.content)) throw new Error('选中的内容刚刚又改过，请再试一次');
    const problem = await store.apply(op);
    if (problem) throw new Error(editProblemMessage(problem));
    if (current()) store.aiNote = note || request;
  } catch (error) {
    if (current()) throw new Error(error?.body?.error || error?.message);
  } finally {
    if (store.ai === job) store.ai = null;
    store.emit();
  }
}

export function cancelDocumentAi(store) {
  store.ai = null;
  store.emit();
}
