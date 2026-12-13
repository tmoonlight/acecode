// markdown → safe HTML 渲染管线。
// 由 markdown-it 14 + highlight.js core(12 种常用语言)驱动:
//   - GFM 表格 / 任务清单 / 嵌套 list / 带 scheme 的 autolink(不识别裸域名)
//   - 代码高亮(c/cpp/js/ts/python/bash/json/diff/markdown/rust/go/yaml)
//   - HTML 解析关闭(html: false),URL scheme 白名单(http/https/mailto/thread/相对)
// 公开 API: renderMarkdown(src) -> string,签名跟旧版一致,Message.jsx 零改。

import MarkdownIt from 'markdown-it';
import markdownItCjkFriendly from 'markdown-it-cjk-friendly';
import taskLists from 'markdown-it-task-lists';
import { classifyFileLink } from './fileLink.js';
import { createMarkdownHighlightCache } from './markdownHighlightCache.js';
import { markdownColorSwatches } from './markdownColorSwatches.js';
import { mermaidFamilyOf, stripMermaidPreamble } from './mermaidSource.js';

import hljs from 'highlight.js/lib/core';
import c          from 'highlight.js/lib/languages/c';
import cpp        from 'highlight.js/lib/languages/cpp';
import javascript from 'highlight.js/lib/languages/javascript';
import typescript from 'highlight.js/lib/languages/typescript';
import python     from 'highlight.js/lib/languages/python';
import bash       from 'highlight.js/lib/languages/bash';
import json       from 'highlight.js/lib/languages/json';
import diff       from 'highlight.js/lib/languages/diff';
import markdown   from 'highlight.js/lib/languages/markdown';
import rust       from 'highlight.js/lib/languages/rust';
import go         from 'highlight.js/lib/languages/go';
import yaml       from 'highlight.js/lib/languages/yaml';

hljs.registerLanguage('c',          c);
hljs.registerLanguage('cpp',        cpp);
hljs.registerLanguage('javascript', javascript);
hljs.registerLanguage('typescript', typescript);
hljs.registerLanguage('python',     python);
hljs.registerLanguage('bash',       bash);
hljs.registerLanguage('json',       json);
hljs.registerLanguage('diff',       diff);
hljs.registerLanguage('markdown',   markdown);
hljs.registerLanguage('rust',       rust);
hljs.registerLanguage('go',         go);
hljs.registerLanguage('yaml',       yaml);

// 常见别名一并归一(markdown-it 用 fence info 第一个 token 当 lang)
const LANG_ALIAS = {
  js: 'javascript',
  jsx: 'javascript',
  ts: 'typescript',
  tsx: 'typescript',
  py: 'python',
  sh: 'bash',
  shell: 'bash',
  zsh: 'bash',
  md: 'markdown',
  yml: 'yaml',
  'c++': 'cpp',
  cxx: 'cpp',
  cc: 'cpp',
  rs: 'rust',
  golang: 'go',
};

function normalizeLang(lang) {
  if (!lang) return '';
  const l = String(lang).trim().toLowerCase();
  return LANG_ALIAS[l] || l;
}

function escapeHtml(s) {
  return String(s)
    .replace(/&/g, '&amp;')
    .replace(/</g, '&lt;')
    .replace(/>/g, '&gt;')
    .replace(/"/g, '&quot;')
    .replace(/'/g, '&#39;');
}

const SOURCE_LINES_ENV = '__acecodeSourceLines';
const STREAMING_ENV = '__acecodeStreaming';

function markdownEnv(source, { streaming = false } = {}) {
  return {
    [SOURCE_LINES_ENV]: String(source || '').replace(/\r\n?/g, '\n').split('\n'),
    [STREAMING_ENV]: streaming,
  };
}

function isCompleteFence(token, env) {
  const lines = env?.[SOURCE_LINES_ENV];
  if (!Array.isArray(lines) || !Array.isArray(token?.map) || token.map.length < 2) return false;
  if (token.map[1] - token.map[0] < 2) return false;
  const closingLine = lines[token.map[1] - 1];
  const marker = String(token.markup || '');
  if (!closingLine || marker.length < 3) return false;
  // 引用块里的围栏,收尾那一行前面带着 `>`(可以嵌套多层),先去掉再数围栏符号。
  const trimmed = closingLine.replace(/^(?:[ \t]*>)+/, '').trimStart();
  let count = 0;
  while (count < trimmed.length && trimmed[count] === marker[0]) count += 1;
  return count >= marker.length && trimmed.slice(count).trim() === '';
}

// Cache completed blocks only: retaining each streaming revision multiplies
// a large code block by the number of retained entries. The LRU also bounds
// source keys plus highlighted HTML to 8 MiB, in addition to 512 entries.
const highlightCache = createMarkdownHighlightCache();

function highlightCode(str, lang, cacheable = true) {
  const norm = normalizeLang(lang);
  const cacheKey = cacheable ? `${norm} ${str}` : '';
  const cached = cacheable ? highlightCache.get(cacheKey) : null;
  if (cached) {
    return cached;
  }

  let result;
  if (norm && hljs.getLanguage(norm)) {
    try {
      result = {
        lang: norm,
        html: hljs.highlight(str, { language: norm, ignoreIllegals: true }).value,
      };
    } catch { /* fall through to plain */ }
  }
  if (!result) {
    result = { lang: norm && hljs.getLanguage(norm) ? norm : '', html: escapeHtml(str) };
  }

  if (cacheable) highlightCache.set(cacheKey, result);
  return result;
}

// 流式中还没闭合的代码块:保留语言 class(样式一致),但不做高亮。逐 token
// 整块重新高亮会每次重建几百个 span,闭合后再一次性高亮。
function registeredLang(lang) {
  const norm = normalizeLang(lang);
  return norm && hljs.getLanguage(norm) ? norm : '';
}

function plainCode(str, lang) {
  return { lang: registeredLang(lang), html: escapeHtml(str) };
}

// 围栏写了 mermaid 就是图。模型偶尔漏写语言名,或者把图类型当语言名写(```flowchart):这时
// 内容第一行是可绘制的图类型开头(flowchart TD、sequenceDiagram ...)才算图。写了别的语言名
// (text、markdown ...)的是有意展示源码,不算。
const MERMAID_FENCE_ALIASES = new Set([
  '', 'mmd', 'mermaidjs', 'flowchart', 'graph', 'sequence', 'sequencediagram', 'state',
  'statediagram', 'statediagram-v2', 'class', 'classdiagram', 'er', 'erdiagram',
]);

function isMermaidFence(normalizedLang, content) {
  if (normalizedLang === 'mermaid') return true;
  if (!MERMAID_FENCE_ALIASES.has(normalizedLang)) return false;
  return Boolean(mermaidFamilyOf(stripMermaidPreamble(String(content || '').replace(/\r\n?/g, '\n')) ?? ''));
}

function fenceLang(token) {
  const info = String(token.info || '').trim();
  return info ? info.split(/\s+/g)[0] : '';
}

// visual 代码块的信息串:第一个词是 visual(不区分大小写),与 C++ 的
// llm/inline_visual_blocks.cpp(IM / TUI 的占位替换)同一规则。
export function isInlineVisualInfo(info) {
  return /^visual(?:$|[\s{])/i.test(String(info || '').trim());
}

const md = new MarkdownIt({
  html: false,        // 禁 raw HTML(XSS 防御)
  linkify: true,      // 自动链接化带 scheme 的 URL / mailto(见下方 fuzzyLink)
  breaks: false,      // 单换行不变 <br>(GFM 行为可选,我们走标准)
  typographer: false, // 不做 smart quotes
  highlight(str, lang) {
    const highlighted = highlightCode(str, lang);
    if (highlighted.lang) {
      return `<pre class="hljs"><code class="hljs language-${escapeHtml(highlighted.lang)}">${highlighted.html}</code></pre>`;
    }
    return `<pre><code>${highlighted.html}</code></pre>`;
  },
});

// Preserve source text while allowing CJK emphasis such as **建议：**共享.
md.use(markdownItCjkFriendly);
md.use(taskLists, { enabled: false, label: false });
md.use(markdownColorSwatches);

// markdown-it 默认 fuzzyLink=true,会把 SKILL.MD / AGENTS.COM / README.md /
// file.rs 这类「名字.后缀」当成域名(.md/.com/.rs 都是真实 TLD)。编码助手
// 输出里这类假阳性远比裸域名常见,关掉 fuzzy,只保留 http(s)://、//host、
// mailto: 以及邮箱。显式 [text](url) 不受影响。
md.linkify.set({ fuzzyLink: false });
md.linkify.add('thread:', {
  validate(text, pos, self) {
    const tail = text.slice(pos);
    if (!self.re.acecodeThread) {
      self.re.acecodeThread = /^\/\/[A-Za-z0-9_-]{1,64}(?:\?[A-Za-z0-9_.=&%-]*)?/;
    }
    const match = self.re.acecodeThread.exec(tail);
    return match ? match[0].length : 0;
  },
});

// 代码明暗切换按钮(太阳 = 切到浅色,月亮 = 切到深色;显示哪个由 globals.css 按
// <html data-code-theme> 决定,所以缓存下来的 HTML 不用随状态重渲染)。点击由
// lib/useCodeThemeToggle.js 在 document 上统一接住。
export function codeThemeToggleHtml() {
  const label = '切换代码深浅色';
  const icon = (variant, file) => `<span class="ace-icon ace-code-theme-icon-${variant}" style="width:14px;height:14px;--ace-icon-url:url('/vs-icons/${file}.svg')" data-monochrome="true" aria-hidden="true"></span>`;
  return `<button type="button" class="ace-code-action-btn ace-code-theme-btn" data-code-theme-toggle="true" aria-label="${label}">`
    + icon('light', 'Brightness') + icon('dark', 'DarkTheme')
    + '</button>';
}

md.renderer.rules.fence = (tokens, idx, _options, env) => {
  const token = tokens[idx];
  const lang = fenceLang(token);
  const normalizedLang = normalizeLang(lang);
  if (isMermaidFence(normalizedLang, token.content)
      && String(token.content || '').trim()
      && isCompleteFence(token, env)) {
    const source = escapeHtml(token.content);
    return `<div class="ace-copyable-code ace-mermaid-diagram" data-code-copy-frame="true" data-code-lang="mermaid" data-mermaid-diagram="source">`
      + `<button type="button" class="ace-code-copy-btn" data-code-copy-button="true" title="复制 Mermaid 源码" aria-label="复制 Mermaid 源码"><span class="ace-icon" style="width:14px;height:14px;--ace-icon-url:url('/vs-icons/Copy.svg')" data-monochrome="true" aria-hidden="true"></span></button>`
      + `<div class="ace-mermaid-render-target" data-mermaid-render-target="true" aria-busy="false"></div>`
      + `<pre class="ace-mermaid-source"><code data-code-copy-source="true" data-mermaid-source="true">${source}</code></pre>`
      + `</div>\n`;
  }
  const complete = isCompleteFence(token, env);
  const highlighted = env?.[STREAMING_ENV] && !complete
    ? plainCode(token.content, lang)
    : highlightCode(token.content, lang, complete);
  const preClass = highlighted.lang ? ' class="hljs"' : '';
  const codeClass = highlighted.lang ? ` class="hljs language-${escapeHtml(highlighted.lang)}"` : '';
  const langAttr = highlighted.lang ? ` data-code-lang="${escapeHtml(highlighted.lang)}"` : '';
  return `<div class="ace-copyable-code" data-code-copy-frame="true"${langAttr}>`
    + '<div class="ace-code-actions" data-code-actions="true">'
    + codeThemeToggleHtml()
    + `<button type="button" class="ace-code-copy-btn" data-code-copy-button="true" title="复制代码" aria-label="复制代码"><span class="ace-icon" style="width:14px;height:14px;--ace-icon-url:url('/vs-icons/Copy.svg')" data-monochrome="true" aria-hidden="true"></span></button>`
    + '</div>'
    + `<pre${preClass}><code${codeClass} data-code-copy-source="true">${highlighted.html}</code></pre>`
    + `</div>\n`;
};

// URL scheme 白名单。markdown-it 的 validateLink 默认放过 javascript: + data:,
// 我们靠 classifyFileLink 收紧:放行外链(http/https/mailto)、会话(thread://)、
// 页内锚点、本地文件路径(相对 / POSIX 绝对 / Windows 盘符),拒绝
// javascript:/data: 等危险 scheme。
// 旧实现的白名单 /^(https?:|mailto:|\/|\.|#)/ 会把裸相对路径 `docs/foo.md` 判非法,
// 导致模型引用的文件链接被剥成纯文本 —— 见 fileLink.js。
md.validateLink = (url) => classifyFileLink(url).kind !== 'reject';

// link_open:外链加 target=_blank rel=noreferrer(避免 referer 泄漏 + 新标签页);
// 本地文件/目录链接打 data-file-path/data-file-kind/data-file-line + class,
// 交给 Message.jsx 的点击拦截:文件走中间详情页预览,目录打开右侧文件栏并定位。
// 会话链接打 data-session-* + 芯片样式,交给全局点击拦截切到对应会话。
const SESSION_LINK_ICON = '<span class="ace-icon ace-cmd-token-glyph" style="width:12px;height:12px;--ace-icon-url:url(\'/vs-icons/NewSession.svg\')" data-monochrome="true" aria-hidden="true"></span>';

function collectLinkLabel(tokens, openIdx) {
  let text = '';
  for (let i = openIdx + 1; i < tokens.length; i += 1) {
    const inner = tokens[i];
    if (!inner || inner.type === 'link_close') break;
    if (inner.type === 'text' || inner.type === 'code_inline') text += inner.content || '';
  }
  return text;
}

const defaultLinkOpen = md.renderer.rules.link_open
  || ((tokens, idx, options, _env, self) => self.renderToken(tokens, idx, options));
md.renderer.rules.link_open = (tokens, idx, options, env, self) => {
  const token = tokens[idx];
  const href = token.attrGet('href') || '';
  const label = collectLinkLabel(tokens, idx);
  const info = classifyFileLink(href, { label });
  if (info.kind === 'external') {
    token.attrSet('target', '_blank');
    token.attrSet('rel', 'noreferrer');
  } else if (info.kind === 'file' || info.kind === 'directory') {
    // href 必须删掉,不能只靠 JS 拦截。本地路径是相对 URL,一旦有哪个渲染位置
    // 忘了挂点击拦截(ToolBlock 的完成总结、会话摘要、SidePanel 预览里的
    // markdown 都曾如此),浏览器就会导航到 http://<daemon>/<路径>,而 daemon 的
    // SPA fallback 对任何未知路径都回 200 + index.html —— 整页重载、React 树重建,
    // 用户看到的是「点个链接前端就崩溃重启回首页」。没有 href 的 <a> 不可导航,
    // 最坏情况只是点了没反应,真实路径只留在 data-file-path 上交给拦截器。
    const hrefIdx = token.attrIndex('href');
    if (hrefIdx >= 0) token.attrs.splice(hrefIdx, 1);
    token.attrSet('data-file-path', info.path);
    token.attrSet('data-file-kind', info.kind);
    if (info.line != null) token.attrSet('data-file-line', String(info.line));
    // 去掉 href 也去掉了原生可聚焦性,补回键盘可达(Enter 由点击拦截器一并处理)。
    token.attrSet('role', 'link');
    token.attrSet('tabindex', '0');
    const cls = token.attrGet('class');
    token.attrSet('class', cls ? cls + ' ace-file-link' : 'ace-file-link');
  } else if (info.kind === 'session') {
    token.attrSet('data-session-id', info.sessionId);
    if (info.workspaceHash) token.attrSet('data-session-workspace', info.workspaceHash);
    if (info.noWorkspace) token.attrSet('data-session-no-workspace', 'true');
    const cls = token.attrGet('class');
    token.attrSet('class', cls ? `${cls} ace-cmd-token ace-thread-link` : 'ace-cmd-token ace-thread-link');
    token.attrSet('title', label || info.sessionId);
  }
  const html = defaultLinkOpen(tokens, idx, options, env, self);
  return info.kind === 'session' ? html + SESSION_LINK_ICON : html;
};

// 对端发来的内容(共享会话):Markdown 图片降成文字,不替对方的地址发请求。
function dropExternalImages(tokens) {
  for (const token of tokens) {
    if (token.type === 'image') {
      token.type = 'text'; token.tag = ''; token.children = null;
    } else if (token.children) dropExternalImages(token.children);
  }
  return tokens;
}

export function renderMarkdown(src, { external = false } = {}) {
  if (!src) return '';
  try {
    const text = String(src);
    const env = markdownEnv(text);
    if (!external) return md.render(text, env);
    return md.renderer.render(dropExternalImages(md.parse(text, env)), md.options, env);
  } catch {
    // 任何 markdown-it 内部异常 → 退化到 escape-only,绝不返回未转义 HTML
    return `<p>${escapeHtml(String(src))}</p>`;
  }
}

// 正文里的本地文件链接(与渲染时打 data-file-path 的判据相同):只取真正的
// Markdown 链接,代码块、行内代码、图片里的路径都不算。回合末尾的文件卡片用它
// 匹配本轮写过的文件并确定展示顺序。
export function extractLocalFileLinks(src) {
  if (!src) return [];
  let tokens;
  try {
    const text = String(src);
    tokens = md.parse(text, markdownEnv(text));
  } catch {
    return [];
  }
  const out = [];
  for (const block of tokens) {
    const children = block?.type === 'inline' && Array.isArray(block.children) ? block.children : [];
    for (let i = 0; i < children.length; i += 1) {
      const token = children[i];
      if (token.type !== 'link_open') continue;
      const info = classifyFileLink(token.attrGet('href') || '', { label: collectLinkLabel(children, i) });
      if (info.kind === 'file' && info.path) out.push(info.path);
    }
  }
  return out;
}

export function renderMarkdownInline(src) {
  if (!src) return '';
  try {
    const text = String(src);
    return md.renderInline(text, markdownEnv(text));
  } catch {
    return escapeHtml(String(src));
  }
}

// 按 top-level block 切块渲染,给流式 assistant 消息用(参考 assistant-ui
// 的 markdown block memoization):每块独立产出 HTML,流式追加时只有尾部
// 块的 HTML 变化,前缀块字符串不变 → React 对 dangerouslySetInnerHTML 做
// 字符串比较后跳过 DOM 更新。稳定前缀的 DOM 完全不动,滚动锚点不被销毁,
// 高度也不会因整树替换瞬时振荡。
//
// 全文只 parse 一次再按块分组交给 renderer,reference link([ref]: url)
// 等跨块状态经 env 全局生效,块序列的 HTML 拼接与 renderMarkdown 全文
// 渲染逐字节一致。
//
// streaming = 消息仍在流式输出:未闭合的代码块不高亮;若它就是最后一个顶层
// 块,返回 { key, openFence: { lang, text } } 而不是 html,由 Message.jsx 渲染
// 成单个文本节点 —— 每次追加只改这个文本节点,不再整块替换 innerHTML。
export function renderMarkdownBlocks(src, { streaming = false, external = false } = {}) {
  if (!src) return [];
  const text = String(src);
  try {
    const env = markdownEnv(text, { streaming });
    const tokens = md.parse(text, env);
    if (external) dropExternalImages(tokens);
    const groups = [];
    let group = [];
    let depth = 0;
    for (const token of tokens) {
      group.push(token);
      depth += token.nesting;
      if (depth === 0) {
        groups.push(group);
        group = [];
      }
    }
    if (group.length) groups.push(group); // 防御:不平衡 token 流也不丢内容
    return groups.map((groupTokens, index) => {
      const only = groupTokens.length === 1 ? groupTokens[0] : null;
      // 顶层 ```visual 代码块交给 InlineVisualBlock 画在隔离框里(openspec add-inline-visuals)。
      // 流式与定稿都返回 visual 块且 key 不变,组件实例(连同 iframe)从头用到尾;
      // 嵌套在列表 / 引用里的不在这里(整组走下面的普通渲染,显示为代码)。
      if (only?.type === 'fence' && isInlineVisualInfo(only.info)) {
        if (external) return { key: index, openFence: { lang: 'text', text: only.content } };
        return { key: index, visual: { text: only.content, closed: isCompleteFence(only, env) } };
      }
      if (streaming && index === groups.length - 1 && only?.type === 'fence'
          && !isCompleteFence(only, env)) {
        return { key: index, openFence: { lang: registeredLang(fenceLang(only)), text: only.content } };
      }
      return { key: index, html: md.renderer.render(groupTokens, md.options, env) };
    });
  } catch {
    return [{ key: 0, html: `<p>${escapeHtml(text)}</p>` }];
  }
}
