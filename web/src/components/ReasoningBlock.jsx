import { useEffect, useRef, useState } from 'react';
import { ActivityLine } from './ActivityLine.jsx';
import { VsIcon } from './Icon.jsx';

// 「展示思考过程」(设置 > 常规 > 对话):一个回合的思考汇成的区域,数据是投影层的
// reasoning_block(lib/transcriptProjection.js)。回合进行中默认展开并跟到最新一行,
// 回合结束后默认收起;用户点过就一直按用户的来。
// 思考按纯文本显示,不走 Markdown:里面出现的 visual / mermaid 代码块不能被执行。
export function ReasoningBlock({ item }) {
  const [userOpen, setUserOpen] = useState(null);
  const live = item?.live === true;
  const open = userOpen ?? live;
  const segments = Array.isArray(item?.segments) ? item.segments : [];
  const lastLength = segments.length > 0 ? segments[segments.length - 1].length : 0;
  const bodyRef = useRef(null);

  useEffect(() => {
    if (!open || !live) return;
    const body = bodyRef.current;
    if (body) body.scrollTop = body.scrollHeight;
  }, [open, live, segments.length, lastLength]);

  if (segments.length === 0) return null;
  const thinking = item?.thinking === true;
  const toggleLabel = open ? '收起思考过程' : '展开思考过程';
  return (
    <div className="flex flex-col" data-reasoning-block="true">
      <ActivityLine
        icon={<VsIcon name="lightbulb" size={13} className="opacity-80" />}
        label={thinking ? '正在思考' : '思考过程'}
        expandable
        expanded={open}
        onToggle={() => setUserOpen(!open)}
        title={toggleLabel}
        ariaLabel={toggleLabel}
        live={thinking}
      />
      {open && (
        <div
          ref={bodyRef}
          className="ml-2 mt-1 max-h-80 overflow-y-auto border-l-2 border-border pl-3 pr-1 text-[12.5px] leading-relaxed text-fg-mute whitespace-pre-wrap break-words"
          data-reasoning-text="true"
        >
          {segments.map((segment, index) => (
            <div key={index} className={index > 0 ? 'mt-2 border-t border-border pt-2' : ''}>
              {segment}
            </div>
          ))}
        </div>
      )}
    </div>
  );
}
