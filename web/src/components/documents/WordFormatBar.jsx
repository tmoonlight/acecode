// Word 预览上方的格式条:段落样式和共用的那几个按钮。
import { SlidePopover } from '../slides/SlideControls.jsx';
import { DocumentFormatBar } from './DocumentFormatBar.jsx';

const ADDED = ['Title', 'heading 1', 'heading 2', 'heading 3', 'heading 4']; // 文档里没有时后台会补上

function styleLabel(name) {
  const heading = /^heading (\d)$/i.exec(name);
  if (heading) return `标题 ${heading[1]}`;
  return { normal: '正文', title: '文档标题', subtitle: '副标题', 'list paragraph': '列表' }[name.toLowerCase()] || name;
}

export function WordFormatBar({ content, editing }) {
  const { look, format, setStyle } = editing;
  const styles = content.styles || [];
  const current = styles.find(({ id }) => id === look?.style);
  const used = new Set((content.paragraphs || []).map(({ style }) => style));
  const names = [
    ...styles.filter((style) => style.default).map(({ name }) => name),
    ...ADDED,
    ...styles.filter(({ id }) => used.has(id)).map(({ name }) => name),
  ].filter((name, at, all) => all.findIndex((other) => other.toLowerCase() === name.toLowerCase()) === at && !/^toc \d$/i.test(name));
  return (
    <DocumentFormatBar look={look ?? {}} disabled={!look} onChange={format}>
      <SlidePopover label="段落样式" width={190} disabled={!look} trigger={(
        <span className="ace-document-format-style">{current ? styleLabel(current.name) : '正文'}</span>
      )}>
        {(close) => names.map((name) => (
          <button key={name} type="button" className="ace-document-format-choice" aria-pressed={name.toLowerCase() === current?.name.toLowerCase()}
            onClick={() => { setStyle(name); close(); }}>
            <span>{styleLabel(name)}</span>
          </button>
        ))}
      </SlidePopover>
    </DocumentFormatBar>
  );
}
