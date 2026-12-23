import { useLayoutEffect, useRef, useState } from 'react';
import { ANNOTATION_BUBBLE_PATH, ANNOTATION_BUBBLE_SIZE, firstLineArea, placeAnnotationBubble } from '../lib/annotationBubble.js';
import { stableBySignature } from '../lib/changeReviewStability.js';
import {
  applySelectionSourceDecorations,
  applyInactiveSourceSelection,
  clearInactiveSourceSelection,
  clearSelectionSourceDecorations,
  groupSelectionDecorations,
  renderedPreviewTextIndex,
  resolveSelectionAnchor,
} from '../lib/selectionSourceDecorations.js';

const STALE_GAP = 28;
const STALE_LEFT = 16;

const relativeTo = (origin) => ({ left, top, width, height }) => ({ left: left - origin.left, top: top - origin.top, width, height });

function measuredMarkers(frame, host, groups) {
  const frameRect = frame.getBoundingClientRect();
  const { top, bottom, left, right } = host.getBoundingClientRect();
  const placed = [];
  const stale = [];
  const markers = [];
  for (const group of groups) {
    const marker = { id: group.id, number: group.annotationNumber, annotations: group.annotations };
    // 编辑器里的标记比这里晚一步画出来,所以量的时候才去找。
    const marks = group.anchor?.status === 'resolved'
      ? [...host.querySelectorAll(`[data-selection-decoration-id="${CSS.escape(group.id)}"]`)] : [];
    if (!marks.length) {
      stale.push(marker);
      continue;
    }
    const rects = marks.flatMap((mark) => [...mark.getClientRects()]).filter(({ width, height }) => width && height);
    if (!rects.length) continue;
    const area = firstLineArea(rects);
    if (area.top > bottom || area.top + area.height < top || area.left > right || area.left + area.width < left) continue;
    const place = placeAnnotationBubble(relativeTo(frameRect)(area), frameRect, placed);
    placed.push(place);
    markers.push({ ...marker, place });
  }
  // 原文已变化的没有地方可指,在左边排成一列。
  let y = Math.max(STALE_GAP, ...placed.map((place) => place.y + STALE_GAP));
  for (const marker of stale) {
    markers.push({ ...marker, stale: true, place: { x: STALE_LEFT, y, angle: -90 } });
    y += STALE_GAP;
  }
  return markers;
}

// place 是圆心和尖角的方向,见 lib/annotationBubble.js。没写文字的没有悬停说明。
export function AnnotationBubble({ number, annotations, place, label, title = label, stale = false }) {
  return (
    <button
      type="button"
      className="ace-selection-annotation-bubble"
      data-stale={stale ? 'true' : 'false'}
      style={{ left: place.x - ANNOTATION_BUBBLE_SIZE / 2, top: place.y - ANNOTATION_BUBBLE_SIZE / 2 }}
      aria-label={label}
    >
      <svg className="ace-selection-annotation-bubble-shape" viewBox="-20 -20 40 40" aria-hidden="true">
        <path d={ANNOTATION_BUBBLE_PATH} transform={`rotate(${place.angle})`} />
      </svg>
      <span className="ace-selection-annotation-bubble-number">{number}</span>
      {(annotations.length > 0 || stale) && (
        <span
          className="ace-selection-annotation-bubble-tooltip"
          data-ace-native-overlay="overlap"
          role="tooltip"
        >
          <span className="ace-selection-annotation-bubble-title">{title}</span>
          {annotations.map((annotation, index) => (
            <span
              className="ace-selection-annotation-bubble-item"
              key={annotation.id || index}
            >
              <span>{index + 1}</span>
              <span>{annotation.text}</span>
            </span>
          ))}
        </span>
      )}
    </button>
  );
}

// 编号气泡和高亮。marks 来自 lib/annotationBubble.js::placeAnnotationMarks;高亮自己画的不用 highlight。
export function AnnotationMarks({ marks, highlight = true, className = '' }) {
  if (!marks.length) return null;
  return (
    <div className={`ace-selection-annotation-layer ${className}`}>
      {highlight && marks.map(({ id, areas }) => areas.map((area, index) => (
        <i key={`${id}-${index}`} className="ace-annotation-area" style={area} />
      )))}
      {marks.map(({ id, annotationNumber, annotations, place }) => (
        <AnnotationBubble key={id} number={annotationNumber} annotations={annotations} place={place} label={`批注 ${annotationNumber}`} />
      ))}
    </div>
  );
}

export function SelectionAnnotationOverlay({
  layoutRevision = 0,
  hostRef,
  contexts = [],
  sourcePath = '',
  sourceText = '',
  contentRevision = '',
  rendered = false,
  inactiveRange = null,
  managedDecorations = false,
}) {
  const frameRef = useRef(0);
  const [appliedGroups, setAppliedGroups] = useState([]);
  const [markers, setMarkers] = useState([]);
  // 流式消息会生成等值的新 contexts。只按当前文件实际装饰内容更新，
  // 避免 clear/apply 拆建 mark 时移除浏览器选区所在的文本节点。
  const decorationGroupsRef = useRef(null);
  const nextGroups = groupSelectionDecorations(
    contexts, sourcePath, rendered ? 'rendered' : 'source', contentRevision,
  );
  decorationGroupsRef.current = stableBySignature(decorationGroupsRef.current, {
    signature: JSON.stringify(nextGroups),
    value: nextGroups,
  });
  const decorationGroups = decorationGroupsRef.current.value;

  useLayoutEffect(() => {
    const host = hostRef?.current;
    if (!host) {
      setAppliedGroups([]);
      return undefined;
    }
    let groups;
    if (managedDecorations) {
      const targetText = renderedPreviewTextIndex(host).text;
      const marks = Array.from(
        host.querySelectorAll?.('[data-selection-decoration-id]') || [],
      );
      groups = decorationGroups.map((group) => ({
        ...group,
        anchor: resolveSelectionAnchor(targetText, group.context),
        marks: marks.filter(
          (mark) => mark.getAttribute('data-selection-decoration-id') === group.id,
        ),
      }));
    } else {
      groups = applySelectionSourceDecorations(host, {
        groups: decorationGroups,
        sourcePath,
        sourceText,
        contentRevision,
        rendered,
      });
      if (!rendered && inactiveRange) applyInactiveSourceSelection(host, inactiveRange);
    }
    setAppliedGroups(groups);
    return () => {
      if (!managedDecorations) {
        clearInactiveSourceSelection(host);
        clearSelectionSourceDecorations(host);
      }
    };
  }, [
    contentRevision,
    decorationGroups,
    hostRef,
    inactiveRange,
    managedDecorations,
    rendered,
    sourcePath,
    sourceText,
  ]);

  useLayoutEffect(() => {
    const host = hostRef?.current;
    const frame = host?.closest?.('.ace-side-preview-code');
    if (!host || !frame) {
      setMarkers([]);
      return undefined;
    }

    const measure = () => {
      frameRef.current = 0;
      setMarkers(measuredMarkers(frame, host, appliedGroups));
    };
    const scheduleMeasure = () => {
      if (frameRef.current) cancelAnimationFrame(frameRef.current);
      frameRef.current = requestAnimationFrame(measure);
    };
    scheduleMeasure();
    host.addEventListener('scroll', scheduleMeasure, { passive: true });
    window.addEventListener('resize', scheduleMeasure);
    const observer = typeof ResizeObserver === 'function'
      ? new ResizeObserver(scheduleMeasure)
      : null;
    observer?.observe(host);
    observer?.observe(frame);
    return () => {
      if (frameRef.current) cancelAnimationFrame(frameRef.current);
      frameRef.current = 0;
      host.removeEventListener('scroll', scheduleMeasure);
      window.removeEventListener('resize', scheduleMeasure);
      observer?.disconnect();
    };
  }, [appliedGroups, hostRef, layoutRevision]);

  if (markers.length === 0) return null;
  return (
    <div className="ace-selection-annotation-layer">
      {markers.map((marker) => (
        <AnnotationBubble
          key={`${marker.id}-${marker.number}`}
          number={marker.number}
          annotations={marker.annotations}
          place={marker.place}
          stale={marker.stale}
          label={marker.stale
            ? `批注 ${marker.number}，原文已变化`
            : `批注 ${marker.number}`}
          title={marker.stale ? `${marker.number} · 原文已变化` : `批注 ${marker.number}`}
        />
      ))}
    </div>
  );
}
