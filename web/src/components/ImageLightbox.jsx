import { isDismissShortcut } from '../lib/shortcutBindings.js';
import { useCallback, useEffect, useLayoutEffect, useRef, useState } from 'react';
import { createPortal, flushSync } from 'react-dom';
import {
  clampLightboxTransform,
  LIGHTBOX_MAX_SCALE,
  LIGHTBOX_MIN_SCALE,
  lightboxCanPan,
  panLightboxTransform,
  zoomLightboxTransform,
} from '../lib/imageLightboxTransform.js';
import {
  createWheelStepper,
  SLIDE_GAP,
  SLIDE_MS,
  swipeIntent,
  swipeOffset,
  swipeStep,
} from '../lib/imageLightboxSwipe.js';
import {
  registerMermaidExportTarget,
  unregisterMermaidExportTarget,
} from '../lib/mermaidExport.js';
import { notifyNativeSurfaceOverlayChange } from '../lib/agentBrowserSurfaceCoordinator.js';
import { useStableCallback } from '../lib/useStableCallback.js';
import { VsIcon } from './Icon.jsx';
import { useOverlayLayer } from './OverlayLayerContext.jsx';

const FIT_TRANSFORM = Object.freeze({ scale: 1, x: 0, y: 0 });
const EMPTY_METRICS = Object.freeze({
  imageWidth: 0,
  imageHeight: 0,
  viewportWidth: 0,
  viewportHeight: 0,
});
const BUTTON_ZOOM_FACTOR = 1.25;
const WHEEL_ZOOM_FACTOR = 1.18;
const SLIDE_AT_REST = Object.freeze({ offset: 0, animate: false });

function sameMetrics(left, right) {
  return left.imageWidth === right.imageWidth
    && left.imageHeight === right.imageHeight
    && left.viewportWidth === right.viewportWidth
    && left.viewportHeight === right.viewportHeight;
}

function prefersReducedMotion() {
  return window.matchMedia?.('(prefers-reduced-motion: reduce)')?.matches === true;
}

// gallery:这张图前后还有别的图时才传(ImageGallery.jsx)。
//   previous / next   旁边那张({ key, src, alt }),没有就是 null
//   earlier           '' | 'available' | 'loading':更早的记录还没加载 / 正在加载
//   position          「3 / 12」
//   onStep(delta)     -1 上一张,1 下一张
export function ImageLightbox({ preview, onClose, contextMenuAttrs, gallery = null }) {
  const zIndex = useOverlayLayer();
  const lightboxRef = useRef(null);
  const viewportRef = useRef(null);
  const imageRef = useRef(null);
  const transformRef = useRef({ ...FIT_TRANSFORM });
  const metricsRef = useRef({ ...EMPTY_METRICS });
  const dragRef = useRef(null);
  const [transform, setTransformState] = useState({ ...FIT_TRANSFORM });
  const [metrics, setMetrics] = useState({ ...EMPTY_METRICS });
  const [dragging, setDragging] = useState(false);
  const [slide, setSlide] = useState(SLIDE_AT_REST);
  const swipeRef = useRef(null);
  const settlingRef = useRef(null);
  const suppressClickRef = useRef(false);
  const wheelStepRef = useRef(null);
  const previewSource = preview?.src || '';
  // 相邻两张可能是同一个地址,换没换图要看 key。
  const previewKey = preview?.key || previewSource;
  const canPrevious = !!gallery && (!!gallery.previous || gallery.earlier === 'available');
  const canNext = !!gallery?.next;
  const previewWidth = Number.isFinite(preview?.width) && preview.width > 0
    ? Math.ceil(preview.width)
    : undefined;
  const previewHeight = Number.isFinite(preview?.height) && preview.height > 0
    ? Math.ceil(preview.height)
    : undefined;
  const previewCanvasColor = typeof preview?.canvasColor === 'string'
    ? preview.canvasColor
    : undefined;
  const mermaidExport = preview?.mermaidExport || null;

  const updateTransform = useCallback((nextValue) => {
    setTransformState((current) => {
      const next = typeof nextValue === 'function' ? nextValue(current) : nextValue;
      transformRef.current = next;
      return next;
    });
  }, []);

  const measure = useCallback(() => {
    const viewport = viewportRef.current;
    const image = imageRef.current;
    if (!viewport || !image) return metricsRef.current;
    const next = {
      imageWidth: image.offsetWidth,
      imageHeight: image.offsetHeight,
      viewportWidth: viewport.clientWidth,
      viewportHeight: viewport.clientHeight,
    };
    metricsRef.current = next;
    setMetrics((current) => (sameMetrics(current, next) ? current : next));
    updateTransform((current) => clampLightboxTransform(current, next));
    return next;
  }, [updateTransform]);

  // 画之前就复位:新的一张不能先按上一张的缩放闪一下。
  useLayoutEffect(() => {
    dragRef.current = null;
    setDragging(false);
    metricsRef.current = { ...EMPTY_METRICS };
    setMetrics({ ...EMPTY_METRICS });
    updateTransform({ ...FIT_TRANSFORM });
  }, [previewKey, previewSource, updateTransform]);

  const finishSlide = useStableCallback(() => {
    const settling = settlingRef.current;
    if (!settling) return;
    window.clearTimeout(settling.timer);
    settlingRef.current = null;
    setSlide(SLIDE_AT_REST);
    gallery?.onStep(settling.delta);
  });

  const advance = useStableCallback((delta, hurried) => {
    if (delta < 0 ? !canPrevious : !canNext) return;
    swipeRef.current = null;
    const target = delta < 0 ? gallery.previous : gallery.next;
    const width = viewportRef.current?.clientWidth || 0;
    if (hurried || !target || !width || prefersReducedMotion()) {
      setSlide(SLIDE_AT_REST);
      gallery.onStep(delta);
      return;
    }
    updateTransform({ ...FIT_TRANSFORM });
    settlingRef.current = { delta, timer: window.setTimeout(finishSlide, SLIDE_MS + 20) };
    setSlide({ offset: -delta * (width + SLIDE_GAP), animate: true });
  });
  // 换一张。上一次还在滑就当场落定再换,连着按方向键不会漏掉,也不用等动画。
  const step = useStableCallback((delta) => {
    const hurried = !!settlingRef.current;
    if (hurried) flushSync(finishSlide);
    advance(delta, hurried);
  });

  // 关掉(或整个卸载)时不留下还没落定的滑动。
  useEffect(() => () => {
    window.clearTimeout(settlingRef.current?.timer);
    settlingRef.current = null;
    swipeRef.current = null;
    suppressClickRef.current = false;
    setSlide(SLIDE_AT_REST);
  }, [!previewSource]);

  const stepFromKey = useStableCallback((event) => {
    if (!gallery || event.isComposing || event.altKey || event.ctrlKey || event.metaKey || event.shiftKey) return;
    if (event.key !== 'ArrowLeft' && event.key !== 'ArrowRight') return;
    event.preventDefault();
    event.stopPropagation();
    step(event.key === 'ArrowLeft' ? -1 : 1);
  });

  useEffect(() => {
    if (!previewSource) return undefined;
    const onKeyDown = (event) => {
      if (!isDismissShortcut(event)) {
        stepFromKey(event);
        return;
      }
      event.preventDefault();
      event.stopPropagation();
      onClose?.();
    };
    window.addEventListener('keydown', onKeyDown, true);
    return () => window.removeEventListener('keydown', onKeyDown, true);
  }, [onClose, previewSource, stepFromKey]);

  useEffect(() => {
    if (!previewSource) return undefined;
    let frame = window.requestAnimationFrame(measure);
    const onResize = () => {
      window.cancelAnimationFrame(frame);
      frame = window.requestAnimationFrame(measure);
    };
    window.addEventListener('resize', onResize);
    return () => {
      window.cancelAnimationFrame(frame);
      window.removeEventListener('resize', onResize);
    };
  }, [measure, previewKey, previewSource]);

  const zoomTo = useCallback((nextScale, clientPoint = null) => {
    const viewport = viewportRef.current;
    const nextMetrics = measure();
    const rect = viewport?.getBoundingClientRect?.();
    const anchor = clientPoint && rect
      ? { x: clientPoint.x - rect.left, y: clientPoint.y - rect.top }
      : undefined;
    updateTransform((current) => zoomLightboxTransform(
      current,
      nextScale,
      nextMetrics,
      anchor,
    ));
  }, [measure, updateTransform]);

  const resetToFit = useCallback(() => {
    updateTransform({ ...FIT_TRANSFORM });
  }, [updateTransform]);

  const stepFromWheel = useStableCallback((event) => {
    if (!gallery || event.ctrlKey || Math.abs(event.deltaX) <= Math.abs(event.deltaY)) return false;
    event.preventDefault();
    event.stopPropagation();
    wheelStepRef.current ||= createWheelStepper();
    const delta = wheelStepRef.current(event);
    if (delta) step(delta);
    return true;
  });

  const handleWheel = useCallback((event) => {
    if (stepFromWheel(event)) return;
    if (event.deltaY === 0) return;
    event.preventDefault();
    event.stopPropagation();
    const factor = event.deltaY < 0 ? WHEEL_ZOOM_FACTOR : (1 / WHEEL_ZOOM_FACTOR);
    zoomTo(transformRef.current.scale * factor, { x: event.clientX, y: event.clientY });
  }, [stepFromWheel, zoomTo]);

  useEffect(() => {
    if (!previewSource) return undefined;
    const viewport = viewportRef.current;
    if (!viewport) return undefined;
    const options = { passive: false };
    viewport.addEventListener('wheel', handleWheel, options);
    return () => viewport.removeEventListener('wheel', handleWheel, options);
  }, [handleWheel, previewSource]);

  const startPan = useCallback((event) => {
    if (event.button !== 0) return;
    const nextMetrics = measure();
    if (!lightboxCanPan(transformRef.current, nextMetrics)) return;
    event.preventDefault();
    event.stopPropagation();
    try {
      event.currentTarget.setPointerCapture?.(event.pointerId);
    } catch {
      // Best effort; regular pointer events continue while the pointer remains over the image.
    }
    dragRef.current = {
      pointerId: event.pointerId,
      startX: event.clientX,
      startY: event.clientY,
      transform: transformRef.current,
    };
    setDragging(true);
  }, [measure]);

  const movePan = useCallback((event) => {
    const drag = dragRef.current;
    if (!drag || drag.pointerId !== event.pointerId) return;
    event.preventDefault();
    event.stopPropagation();
    updateTransform(panLightboxTransform(drag.transform, {
      x: event.clientX - drag.startX,
      y: event.clientY - drag.startY,
    }, metricsRef.current));
  }, [updateTransform]);

  const stopPan = useCallback((event) => {
    const drag = dragRef.current;
    if (!drag || (event.pointerId != null && drag.pointerId !== event.pointerId)) return;
    dragRef.current = null;
    setDragging(false);
    event.stopPropagation?.();
    try {
      if (event.currentTarget?.hasPointerCapture?.(drag.pointerId)) {
        event.currentTarget.releasePointerCapture?.(drag.pointerId);
      }
    } catch {
      // Pointer may already have been released by the browser.
    }
  }, []);

  // 左右滑动换图:从图片或旁边的空处按下都行。放大到能平移时,拖动归平移(startPan 会拦下)。
  const startSwipe = (event) => {
    if (!gallery || event.button !== 0 || settlingRef.current) return;
    if (lightboxCanPan(transformRef.current, metricsRef.current)) return;
    swipeRef.current = {
      pointerId: event.pointerId, startX: event.clientX, startY: event.clientY,
      active: false, lastX: event.clientX, lastAt: event.timeStamp, speed: 0,
    };
  };
  const moveSwipe = (event) => {
    const swipe = swipeRef.current;
    if (!swipe || swipe.pointerId !== event.pointerId) return;
    const dx = event.clientX - swipe.startX;
    if (!swipe.active) {
      const intent = swipeIntent(dx, event.clientY - swipe.startY);
      if (intent === 'ignore') swipeRef.current = null;
      if (intent !== 'swipe') return;
      swipe.active = true;
      // 确定在滑了才捕获指针:一按下就捕获,普通点击的目标会变成外层,点图片就关掉了。
      suppressClickRef.current = true;
      try {
        event.currentTarget.setPointerCapture?.(event.pointerId);
      } catch {
        // 指针已经松开。
      }
    }
    const elapsed = event.timeStamp - swipe.lastAt;
    if (elapsed > 0) swipe.speed = (event.clientX - swipe.lastX) / elapsed;
    swipe.lastX = event.clientX;
    swipe.lastAt = event.timeStamp;
    setSlide({ offset: swipeOffset(dx, { canPrevious, canNext }), animate: false });
  };
  const stopSwipe = (event) => {
    const swipe = swipeRef.current;
    if (!swipe || swipe.pointerId !== event.pointerId) return;
    swipeRef.current = null;
    if (!swipe.active) return;
    // 松手紧跟着的那次 click 在同一个任务里派发,过了就不再拦。
    window.setTimeout(() => { suppressClickRef.current = false; }, 0);
    // 停住一会儿再松手不算甩。
    const speed = event.timeStamp - swipe.lastAt > 80 ? 0 : swipe.speed;
    const delta = event.type === 'pointerup' ? swipeStep(event.clientX - swipe.startX, {
      width: viewportRef.current?.clientWidth || 0, speed, canPrevious, canNext,
    }) : 0;
    if (delta) step(delta);
    else setSlide({ offset: 0, animate: true });
  };
  const swallowSwipeClick = (event) => {
    if (!suppressClickRef.current) return;
    suppressClickRef.current = false;
    event.preventDefault();
    event.stopPropagation();
  };

  useEffect(() => {
    const element = lightboxRef.current;
    if (!element || !mermaidExport) return undefined;
    if (!registerMermaidExportTarget(element, mermaidExport)) return undefined;
    return () => unregisterMermaidExportTarget(element);
  }, [mermaidExport]);

  useLayoutEffect(() => {
    if (!previewSource) return undefined;
    notifyNativeSurfaceOverlayChange();
    return () => notifyNativeSurfaceOverlayChange();
  }, [previewSource]);

  if (!previewSource) return null;

  const canPan = lightboxCanPan(transform, metrics);
  const controlClass = 'h-8 min-w-8 px-2 rounded-md text-fg border border-border '
    + 'bg-surface hover:bg-surface-hi disabled:opacity-40 disabled:cursor-default '
    + 'flex items-center justify-center';
  const stepClass = 'absolute top-1/2 -translate-y-1/2 z-10 w-11 h-11 rounded-full bg-surface text-fg '
    + 'border border-border shadow-lg hover:bg-surface-hi flex items-center justify-center '
    + 'disabled:opacity-40 disabled:cursor-default disabled:hover:bg-surface';
  // 旁边两张一直挂在左右两侧:滑动时看得到,换过去时也已经加载好。key 让换图时沿用同一个元素。
  const neighbors = gallery
    ? [[-1, gallery.previous], [1, gallery.next]].filter(([, image]) => !!image?.src)
    : [];
  const zoomedIn = transform.scale > 1;

  return createPortal(
    <div
      ref={lightboxRef}
      className="fixed inset-0 z-[80] overflow-hidden bg-black/70"
      style={{ zIndex }}
      data-ace-native-overlay="blocking"
      data-mermaid-export-target={mermaidExport ? 'true' : undefined}
      role="dialog"
      aria-modal="true"
      aria-label="图片预览"
      onClickCapture={swallowSwipeClick}
      onClick={() => onClose?.()}
    >
      <div
        ref={viewportRef}
        className={`absolute inset-6 ${zoomedIn ? 'overflow-hidden' : ''}`}
        style={gallery ? { touchAction: 'none' } : undefined}
        onPointerDown={startSwipe}
        onPointerMove={moveSwipe}
        onPointerUp={stopSwipe}
        onPointerCancel={stopSwipe}
        onLostPointerCapture={stopSwipe}
      >
        <div
          className="absolute inset-0"
          style={{
            transform: slide.offset ? `translate3d(${slide.offset}px, 0, 0)` : undefined,
            transition: slide.animate ? `transform ${SLIDE_MS}ms ease-out` : 'none',
          }}
        >
        {neighbors.map(([side, image]) => (
          <div
            key={image.key || image.src}
            className="absolute inset-0 flex items-center justify-center"
            style={{ transform: `translateX(calc(${side * 100}% + ${side * SLIDE_GAP}px))` }}
            aria-hidden="true"
          >
            <img
              src={image.src}
              alt=""
              className="max-w-full max-h-full object-contain shadow-xl select-none"
              draggable="false"
            />
          </div>
        ))}
        <div key={previewKey} className="absolute inset-0 flex items-center justify-center">
        <img
          ref={imageRef}
          src={previewSource}
          alt={preview.alt || ''}
          width={previewWidth}
          height={previewHeight}
          className="max-w-full max-h-full object-contain shadow-xl select-none"
          {...contextMenuAttrs}
          draggable="false"
          onLoad={measure}
          onDragStart={(event) => event.preventDefault()}
          onClick={(event) => event.stopPropagation()}
          onPointerDown={startPan}
          onPointerMove={movePan}
          onPointerUp={stopPan}
          onPointerCancel={stopPan}
          onLostPointerCapture={stopPan}
          style={{
            cursor: dragging ? 'grabbing' : (canPan ? 'grab' : 'zoom-in'),
            backgroundColor: previewCanvasColor,
            touchAction: 'none',
            transform: `translate3d(${transform.x}px, ${transform.y}px, 0) scale(${transform.scale})`,
            transformOrigin: 'center center',
            transition: dragging ? 'none' : 'transform 80ms ease-out',
            willChange: 'transform',
          }}
        />
        </div>
        </div>
      </div>

      {gallery ? (
        <>
          <button
            type="button"
            className={`${stepClass} left-5`}
            aria-label="上一张图片"
            title="上一张"
            aria-busy={gallery.earlier === 'loading' || undefined}
            disabled={!canPrevious && gallery.earlier !== 'loading'}
            onClick={(event) => {
              event.stopPropagation();
              step(-1);
            }}
          >
            {gallery.earlier === 'loading'
              ? <span className="ace-spinner" aria-hidden="true" />
              : <VsIcon name="GlyphDown" size={22} className="rotate-90" />}
          </button>
          <button
            type="button"
            className={`${stepClass} right-5`}
            aria-label="下一张图片"
            title="下一张"
            disabled={!canNext}
            onClick={(event) => {
              event.stopPropagation();
              step(1);
            }}
          >
            <VsIcon name="GlyphDown" size={22} className="-rotate-90" />
          </button>
        </>
      ) : null}

      <div
        className="absolute top-3 left-1/2 -translate-x-1/2 z-10 flex items-center gap-1 p-1 rounded-lg bg-surface border border-border shadow-lg"
        onClick={(event) => event.stopPropagation()}
      >
        {gallery?.position ? (
          <span className="px-2 text-xs tabular-nums text-fg-2 whitespace-nowrap" data-image-position="true">
            {gallery.position}
          </span>
        ) : null}
        <button
          type="button"
          className={controlClass}
          aria-label="缩小预览"
          title="缩小"
          disabled={transform.scale <= LIGHTBOX_MIN_SCALE}
          onClick={() => zoomTo(transformRef.current.scale / BUTTON_ZOOM_FACTOR)}
        >
          <VsIcon name="Minus" size={15} />
        </button>
        <button
          type="button"
          className={`${controlClass} min-w-[58px] text-xs tabular-nums`}
          aria-label="适应窗口"
          title="适应窗口"
          onClick={resetToFit}
        >
          {Math.round(transform.scale * 100)}%
        </button>
        <button
          type="button"
          className={controlClass}
          aria-label="放大预览"
          title="放大"
          disabled={transform.scale >= LIGHTBOX_MAX_SCALE}
          onClick={() => zoomTo(transformRef.current.scale * BUTTON_ZOOM_FACTOR)}
        >
          <VsIcon name="add" size={15} />
        </button>
      </div>

      <button
        type="button"
        className="absolute top-3 right-3 z-10 w-8 h-8 rounded-md bg-surface text-fg border border-border flex items-center justify-center"
        aria-label="关闭预览"
        title="关闭"
        onClick={(event) => {
          event.stopPropagation();
          onClose?.();
        }}
      >
        <VsIcon name="close" size={15} />
      </button>

      <div className="pointer-events-none absolute bottom-3 left-1/2 -translate-x-1/2 z-10 px-2 py-1 rounded-md bg-surface border border-border text-xs text-fg-2">
        滚轮缩放 | 按住左键拖动
      </div>
    </div>,
    document.body,
  );
}
