// 批注过的地方在预览里的编号和底色,编号与输入框里的引用卡片相同。
// 只画属于当前内容的:文件被改过之后位置不再可靠,编号收起。
import { useLayoutEffect, useMemo, useState } from 'react';
import { placeAnnotationMarks } from '../../lib/annotationBubble.js';
import { groupSelectionAnnotationContexts } from '../../lib/selectionChatContext.js';
import { shortRevision } from '../../lib/documents/documentContext.js';
import { AnnotationMarks } from '../SelectionAnnotationOverlay.jsx';

export function DocumentRequestMarks({ contexts, sourcePath, store, frameRef, locate, layout }) {
  const generation = store.generation;
  const groups = useMemo(() => {
    const revisions = new Set([...store.revisions].map(shortRevision));
    return groupSelectionAnnotationContexts(contexts, { sourcePath })
      .filter((group) => revisions.has(group.context.source.content_revision));
  }, [contexts, sourcePath, store, generation]);
  const [marks, setMarks] = useState([]);

  // locate 每次渲染都是新的,位置变化由 layout 表示。
  useLayoutEffect(() => {
    const frame = frameRef.current?.getBoundingClientRect();
    if (!frame || !groups.length) {
      setMarks((current) => (current.length ? [] : current));
      return;
    }
    setMarks(placeAnnotationMarks(groups.map((group) => ({ ...group, areas: locate(group.context.source) })), frame));
  }, [groups, layout, frameRef]);

  return <AnnotationMarks marks={marks} className="ace-document-requests" />;
}
