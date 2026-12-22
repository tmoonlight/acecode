// 向 AI 提过要求的地方在预览里的编号和底色,编号与输入框里的引用卡片相同。
// 只画属于当前内容的:文件被改过之后位置不再可靠,编号收起。
import { useLayoutEffect, useMemo, useState } from 'react';
import { groupSelectionAnnotationContexts } from '../../lib/selectionChatContext.js';
import { shortRevision } from '../../lib/documents/documentContext.js';
import { AnnotationBubble } from '../SelectionAnnotationOverlay.jsx';

const BUBBLE = 23;

export function DocumentRequestMarks({ contexts, sourcePath, store, frameRef, locate, layout }) {
  const generation = store.generation;
  const groups = useMemo(() => {
    const revisions = new Set([...store.revisions].map(shortRevision));
    return groupSelectionAnnotationContexts(contexts, { sourcePath })
      .filter((group) => group.annotationNumber && revisions.has(group.context.source.content_revision));
  }, [contexts, sourcePath, store, generation]);
  const [marks, setMarks] = useState([]);

  // locate 每次渲染都是新的,位置变化由 layout 表示。
  useLayoutEffect(() => {
    const frame = frameRef.current?.getBoundingClientRect();
    if (!frame || !groups.length) {
      setMarks((current) => (current.length ? [] : current));
      return;
    }
    setMarks(groups.flatMap((group) => {
      const areas = locate(group.context.source).filter((area) => area.top < frame.height && area.top + area.height > 0);
      if (!areas.length) return [];
      const clamp = (value, size) => Math.min(Math.max(2, value), Math.max(2, size - BUBBLE - 2));
      return [{
        group, areas,
        left: clamp(Math.max(...areas.map((area) => area.left + area.width)) - 6, frame.width),
        top: clamp(areas[0].top - BUBBLE + 6, frame.height),
      }];
    }));
  }, [groups, layout, frameRef]);

  if (!marks.length) return null;
  return (
    <div className="ace-selection-annotation-layer ace-document-requests">
      {marks.map(({ group, areas }) => areas.map((area, index) => (
        <i key={`${group.id}-${index}`} className="ace-document-request-area" style={area} />
      )))}
      {marks.map(({ group, left, top }) => (
        <AnnotationBubble key={group.id} number={group.annotationNumber} annotations={group.annotations}
          left={left} top={top} label={`要求 ${group.annotationNumber}`} />
      ))}
    </div>
  );
}
