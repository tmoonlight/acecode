// markdownPlainText.js 单测:三类输入各自的转换规则。
import assert from 'node:assert/strict';
import { markdownToPlainText, stripInlineMarks, stripMarkdownMarks } from './markdownPlainText.js';

function run(name, fn) {
  try {
    fn();
    console.log(`[pass] ${name}`);
  } catch (error) {
    console.error(`[fail] ${name}`);
    throw error;
  }
}

// 场景:一条完整回复里出现各种常用格式。
// 期望:只留读者在对话里看到的文字,一段一行。
run('markdownToPlainText 去掉格式符号', () => {
  assert.equal(
    markdownToPlainText('# 标题\n\n**注意：**请重启，~~旧~~ *斜体*\n\n> 引用\n\n1. 第一\n2. [ ] 待办\n- [x] 完成\n\n---\n[说明](a.md) ![截图](b.png)'),
    '标题\n注意：请重启，旧 斜体\n引用\n第一\n待办\n完成\n说明 截图',
  );
});

// 场景:代码里的星号、井号、尖括号是内容。
// 期望:原样保留。回归:桌宠卡片曾用正则删符号,把 C# 变成 C。
run('markdownToPlainText 保留内容里的符号', () => {
  assert.equal(markdownToPlainText('用 C# 写，匹配 `**/*`，见 #12，vector<int>'), '用 C# 写，匹配 **/*，见 #12，vector<int>');
});

// 场景:正文夹着代码块和表格;或整条回复只有代码、表格、图。
// 期望:有正文时跳过它们;没有正文时显示其中的文字,图用固定名称代替源码,都不返回空串。
run('markdownToPlainText 跳过代码和表格，但不返回空串', () => {
  assert.equal(markdownToPlainText('改好了：\n```js\nlet a\n```\n|a|b|\n|-|-|\n|1|2|\n\n请看'), '改好了：\n请看');
  assert.equal(markdownToPlainText('```js\nlet a = 1;\n```'), 'let a = 1;');
  assert.equal(markdownToPlainText('|a|b|\n|-|-|\n|1|2|'), 'a\nb\n1\n2');
  assert.equal(markdownToPlainText('```visual\n<div>x</div>\n```'), '可视化图表');
});

// 场景:空输入、缺字段。
// 期望:返回空串,由调用方决定默认文案。
run('markdownToPlainText 空输入', () => {
  assert.equal(markdownToPlainText(undefined), '');
  assert.equal(markdownToPlainText('  \n '), '');
});

// 场景:提问、选项、按钮里的短文案。
// 期望:去掉加粗、删除线、反引号;链接保留地址,换行和缩进不变。
run('stripInlineMarks 去掉行内标记', () => {
  assert.equal(stripInlineMarks('把 `random-files` 放在**哪里**？\n  1. 当前目录\n  2. [文档](https://a.b)'),
    '把 random-files 放在哪里？\n  1. 当前目录\n  2. 文档 (https://a.b)');
  assert.equal(stripInlineMarks(undefined), '');
});

// 场景:选项里是路径、文件名、算式,用户要据此作决定。
// 期望:一个字符都不能少(按完整 Markdown 解析会丢反斜杠和下划线)。
run('stripInlineMarks 不改路径、文件名和算式', () => {
  for (const text of ['C:\\.acecode\\_tmp\\*.log', '__init__.py', '2*3*4', '# 1 号方案', '- 保留', 'a && b &lt;', '<https://a.b>', '**没有收尾']) {
    assert.equal(stripInlineMarks(text), text);
  }
});

// 场景:流式输出的末尾片段,标记只剩一半。
// 期望:标题、列表、加粗、反引号去掉;C# 与算式里的符号保留。
run('stripMarkdownMarks 清理半截标记', () => {
  assert.equal(stripMarkdownMarks('面**结论\n## 小节\n* 用 C# 写 `a'), '面结论\n小节\n用 C# 写 a');
  assert.equal(stripMarkdownMarks('*斜体* 2*3 2 * 3'), '斜体 2*3 2 * 3');
});
