import assert from 'node:assert/strict';
import test from 'node:test';
import { arrangePages } from './wordPages.js';

// 预览库读出来的文档树,只写用得到的字段。
const text = (value) => ({ type: 'run', children: [{ type: 'text', text: value }] });
const PAGE = { type: 'break', break: 'page' };
const mark = (n) => ({ type: 'bookmarkStart', name: `_ace_p${n}` });
const paragraph = (children, more) => ({ type: 'paragraph', children: children.map((item) => (typeof item === 'string' ? text(item) : item)), ...more });
const run = (...children) => ({ type: 'run', children: children.map((item) => (typeof item === 'string' ? { type: 'text', text: item } : item)) });

const written = (node) => (node.type === 'text' ? node.text : (node.children ?? []).map(written).join(''));
// 整理完以后,库按「段落末尾的分页符」断开。写成每一页上各段的文字。
function arrange(children, { props = {}, styles = [] } = {}) {
  const document = { documentPart: { body: { children, props } }, stylesPart: { styles } };
  arrangePages(document);
  const result = [[]];
  for (const block of document.documentPart.body.children) {
    if (block.cssStyle?.display !== 'none') result.at(-1).push(written(block));
    const breaks = JSON.stringify(block).split('"break":"page"').length - 1;
    assert.ok(breaks <= 1 && (!breaks || block.children.at(-1).children?.at(-1).break === 'page'), '分页符只在段尾,一段最多一个');
    if (breaks) result.push([]);
  }
  return { result, blocks: document.documentPart.body.children };
}
const pages = (...args) => arrange(...args).result;

// 用户 2026-12-23 反馈:有分页符的文档在预览里挤在一起。页数和每段在第几页都与真 Word 对过。
// 场景:Ctrl+Enter 单独一段、连按两次、句子中间、一段里两个、修订插入的、第一段前面就有。期望:每一处都换页。
test('every page break starts a new page', () => {
  assert.deepEqual(pages([paragraph(['甲']), paragraph([run(PAGE)]), paragraph(['乙'])]), [['甲', ''], ['乙']]);
  assert.deepEqual(pages([paragraph(['甲']), paragraph([run(PAGE)]), paragraph([run(PAGE)]), paragraph(['乙'])]), [['甲', ''], [''], ['乙']]);
  assert.deepEqual(pages([paragraph([run('一', PAGE, '二', PAGE, '三')]), paragraph(['尾'])]), [['一'], ['二'], ['三', '尾']]);
  assert.deepEqual(pages([paragraph(['甲', { type: 'inserted', children: [run(PAGE)] }]), paragraph(['乙'])]), [['甲'], ['乙']]);
});

// 场景:「段前分页」直接设在段落上、写在样式里、从上级样式继承、样式里有但这一段关掉、设在表格第一格。
// 期望:前四种照设置来;表格整张换页;已经在一页开头的不再多出一张空白页。
test('a paragraph set to start a page does so', () => {
  const styles = [
    { id: 'Chapter', paragraphProps: { pageBreakBefore: true } }, { id: 'Sub', basedOn: 'Chapter', paragraphProps: {} }, { id: 'Body', paragraphProps: {} },
  ];
  const before = { pageBreakBefore: true };
  assert.deepEqual(pages([
    paragraph(['首'], before), paragraph(['直接'], before), paragraph(['样式'], { styleName: 'Chapter' }), paragraph(['继承'], { styleName: 'Sub' }),
    paragraph(['关掉'], { styleName: 'Chapter', pageBreakBefore: false }), paragraph(['普通'], { styleName: 'Body' }),
    paragraph([run(PAGE)]), paragraph(['紧跟'], before),
  ], { styles }), [['首'], ['直接'], ['样式'], ['继承', '关掉', '普通', ''], ['紧跟']]);
  assert.equal(styles[0].paragraphProps.pageBreakBefore, false, '库不再按样式自己拆一次');
  const table = { type: 'table', children: [{ type: 'row', children: [{ type: 'cell', children: [paragraph(['格'], before)] }] }] };
  assert.deepEqual(pages([paragraph(['甲']), table, paragraph(['乙'], before)]), [['甲'], ['格'], ['乙']]);
});

// 场景:下一页、连续两种分节;文件里留着 Word 上次排版的自动换页记号。
// 期望:只有「下一页」换页,连续的留在同一页;记号不算。回归:连续的分节曾被拆成两页。
test('only sections that start on a new page do', () => {
  const stale = run('乙', { type: 'break', break: 'lastRenderedPageBreak' }, '续');
  assert.deepEqual(pages([
    paragraph(['甲'], { sectionProps: {} }), paragraph([stale], { sectionProps: { type: 'nextPage' } }), paragraph(['丙'], { sectionProps: { type: 'continuous' } }), paragraph(['丁']),
  ], { props: { type: 'oddPage' } }), [['甲'], ['乙续', '丙'], ['丁']]);
});

// 场景:分页符在标题文字前面;列表里的一条在中间换页。
// 期望:段落编号的书签跟着有字的那一截(预览里才能就地改);列表序号只出现一次;分节设置只留在最后一截。
test('the paragraph number and the list number stay with the text', () => {
  const lead = arrange([paragraph([mark(1), run(PAGE, '标题')])]);
  assert.deepEqual(lead.result, [[''], ['标题']]);
  assert.deepEqual(lead.blocks.map((block) => block.children.some(({ type }) => type === 'bookmarkStart')), [false, true]);
  const numbering = { id: '3', level: 0 };
  const list = arrange([paragraph([mark(1), run('列三', PAGE, '续')], { numbering, sectionProps: { type: 'nextPage' } }), paragraph(['后'])]);
  assert.deepEqual(list.result, [['列三'], ['续'], ['后']]);
  assert.deepEqual(list.blocks.map((block) => [block.numbering?.id, !!block.sectionProps]), [['3', false], ['none', true], [undefined, false]]);
});
