// 文件详情里的幻灯片编辑器(docs/slides.md)。桌面版里工作区内的 .pptx 可以直接改,其它情况只读显示。
import { useEffect, useRef, useState, useSyncExternalStore } from 'react';
import '../../styles/slide-editor.css';
import { CONTEXT_MENU_DELEGATE_EVENT, openDesktopContextMenu } from '../../lib/desktopContextMenu.js';
import { editingHistoryAction } from '../../lib/editingHistoryShortcuts.js';
import { isWindowsRedoKey } from '../../lib/htmlPageFrame.js';
import { pinSlideSelection } from '../../lib/slides/selectionContext.js';
import { slideDocuments } from '../../lib/slides/slideDocuments.js';
import { isDismissShortcut, isMacShortcutHost, isShortcut } from '../../lib/shortcutBindings.js';
import { useWorkbenchState } from '../../lib/useWorkbenchState.js';
import { VsIcon } from '../Icon.jsx';
import { toast } from '../Toast.jsx';
import { SlideButton, SlidePopover } from './SlideControls.jsx';
import { SlideInspector } from './SlideInspector.jsx';
import { SlideRail } from './SlideRail.jsx';
import { MAX_ZOOM, MIN_ZOOM, SlideStage } from './SlideStage.jsx';

const CHECK_INTERVAL_MS = 2000;
const CONTEXT_MENU_DELEGATE = 'slide-editor';
const ZOOM_STEP = 1.25;
const NUDGE_PX = 1;
const NUDGE_FAST_PX = 10;
const SHAPES = Object.freeze([
  ['rect', 'ShapeRectangle', '矩形'], ['roundRect', 'ShapeRounded', '圆角矩形'], ['ellipse', 'ShapeEllipse', '椭圆'],
  ['triangle', 'ShapeTriangle', '三角形'], ['diamond', 'ShapeDiamond', '菱形'], ['rightArrow', 'ShapeArrow', '右箭头'],
  ['chevron', 'ShapeChevron', 'V 形箭头'], ['star5', 'ShapeStar', '五角星'],
]);
const SAVE_LABELS = Object.freeze({ saved: '已保存', saving: '正在保存', failed: '未保存', busy: '文件被其他程序占用，稍后再存' });

function loadErrorMessage(error) {
  const reason = error?.body?.error;
  if (reason === 'file too large') return '文件过大，无法打开';
  if (reason === 'not found') return '文件不存在';
  if (reason === 'unreadable presentation') {
    return error.body.detail === 'encrypted or legacy file' ? '这个 PPT 设了密码，无法打开' : '这个 PPT 已损坏，无法打开';
  }
  if (error?.status === 404) return '当前后台版本不支持打开 PPT，请重启 ACECode';
  return error?.message || '读取失败';
}

async function readPicture(file) {
  const bitmap = await createImageBitmap(file);
  const { width, height } = bitmap;
  bitmap.close?.();
  const url = await new Promise((resolve, reject) => {
    const reader = new FileReader();
    reader.onload = () => resolve(String(reader.result));
    reader.onerror = () => reject(reader.error);
    reader.readAsDataURL(file);
  });
  return { name: file.name, contentType: file.type, base64: url.slice(url.indexOf(',') + 1), width, height };
}

export default function SlideEditor({ api, cwd, path, sourcePath, owner, sessionId, reloadRevision = 0, renderMenu }) {
  const [lease, setLease] = useState(null);
  useEffect(() => {
    const next = slideDocuments.acquire(api, cwd, path);
    setLease(next);
    return () => next.release();
  }, [api, cwd, path]);
  if (!lease || lease.store.path !== path || lease.store.cwd !== cwd) {
    return <div className="ace-empty-state">{renderMenu()}加载中...</div>;
  }
  return (
    <SlideEditorView store={lease.store} sourcePath={sourcePath} owner={owner} sessionId={sessionId}
      reloadRevision={reloadRevision} renderMenu={renderMenu} />
  );
}

function SlideEditorView({ store, sourcePath, owner, sessionId, reloadRevision, renderMenu }) {
  useSyncExternalStore(store.subscribe, store.getVersion, store.getVersion);
  const rootRef = useRef(null);
  const pictureRef = useRef(null);
  const fieldKey = `${store.cwd}:${store.path}`;
  const [savedSlide, setSavedSlide] = useWorkbenchState(owner, `slideIndex:${fieldKey}`, 0);
  const [notesOpen, setNotesOpen] = useWorkbenchState(owner, 'slideNotesOpen', false);
  const [inspectorOpen, setInspectorOpen] = useWorkbenchState(owner, 'slideInspectorOpen', false);
  const [zoom, setZoom] = useState(1);
  const [asking, setAsking] = useState(false);
  const ready = store.status === 'ready';
  const generation = ready ? store.generation : 0;

  // 重新打开页面(刷新、换窗口)后回到上次那一页。
  useEffect(() => {
    if (generation === 1 && savedSlide) store.goTo(Math.min(savedSlide, store.snapshot.slides.length - 1));
  }, [generation]); // 只在第一次读完时恢复
  const slideIndex = ready ? store.slideIndex : 0;
  useEffect(() => { if (generation) setSavedSlide(slideIndex); }, [generation, setSavedSlide, slideIndex]);

  // 文件可能被对话里的 AI 或 PowerPoint 改掉:看得见的时候每两秒问一次。
  useEffect(() => {
    const check = () => { if (!document.hidden) void store.checkRevision(); };
    check();
    const timer = setInterval(check, CHECK_INTERVAL_MS);
    return () => clearInterval(timer);
  }, [store, reloadRevision]);

  const selectionKey = store.selection.join();
  useEffect(() => { setAsking(false); }, [selectionKey, slideIndex]);

  const addToChat = () => {
    if (!pinSlideSelection(store, sourcePath || store.path)) toast({ kind: 'err', text: '输入框当前不可用' });
  };

  useEffect(() => {
    const onDelegate = (event) => {
      const { detail } = event;
      if (detail.handled || detail.name !== CONTEXT_MENU_DELEGATE || !rootRef.current?.contains(detail.element)) return;
      const thumb = detail.target?.closest?.('[data-slide-index]');
      const items = [];
      if (thumb) {
        const index = Number(thumb.dataset.slideIndex);
        store.goTo(index);
        if (store.editable) {
          items.push(
            { id: 'slide_new', label: '在下方新建', group: 'slides', onSelect: () => store.newSlide() },
            { id: 'slide_duplicate', label: '复制一页', group: 'slides', onSelect: () => store.duplicateSlide(index) },
            ...(store.snapshot.slides.length > 1
              ? [{ id: 'slide_delete', label: '删除页面', group: 'slides-delete', onSelect: () => store.deleteSlide(index) }] : []),
          );
        }
      } else if (detail.target?.closest?.('[data-slide-stage]') && store.selection.length && store.editable && !store.review) {
        items.push(
          { id: 'slide_ai', label: '让 AI 改', group: 'slide-ai', onSelect: () => setAsking(true) },
          { id: 'slide_chat', label: '加入对话', group: 'slide-ai', onSelect: addToChat },
          { id: 'slide_front', label: '移到最前', group: 'slide-order', onSelect: () => store.reorderSelection('front') },
          { id: 'slide_back', label: '移到最后', group: 'slide-order', onSelect: () => store.reorderSelection('back') },
          { id: 'slide_remove', label: '删除', group: 'slide-remove', onSelect: () => store.removeSelection() },
        );
      }
      if (!items.length) return;
      detail.handled = true;
      openDesktopContextMenu({
        x: detail.x, y: detail.y, target: detail.target, placement: 'pointer', includeContextActions: false, showIcons: false, leadingItems: items,
      });
    };
    window.addEventListener(CONTEXT_MENU_DELEGATE_EVENT, onDelegate);
    return () => window.removeEventListener(CONTEXT_MENU_DELEGATE_EVENT, onDelegate);
  });

  if (store.status === 'error') {
    return (
      <div className="ace-empty-state">
        {renderMenu()}
        <div className="text-danger text-[12px] mb-1">{loadErrorMessage(store.loadError)}</div>
        <div className="text-fg-mute text-[10px] opacity-70 break-all">{store.path}</div>
      </div>
    );
  }
  if (!ready) return <div className="ace-empty-state">{renderMenu()}加载中...</div>;

  const { review, editable } = store;
  const total = store.snapshot.slides.length;

  // 只在焦点落在编辑器里时才收到按键,不抢输入框和其它面板的。
  const onKeyDown = (event) => {
    if (event.defaultPrevented || event.nativeEvent.isComposing || event.keyCode === 229) return;
    const field = event.target.closest('input, textarea');
    const inText = field?.dataset.slideTextInput === 'true';
    if (field && !inText) return;
    const run = (action) => {
      event.preventDefault();
      event.stopPropagation();
      action();
    };
    const command = event.ctrlKey || event.metaKey;
    const key = event.key.toLowerCase();
    if (review) {
      if (event.key === 'Enter') run(() => store.settleReview(true));
      else if (isDismissShortcut(event)) run(() => store.settleReview(false));
      return;
    }
    const history = editingHistoryAction(event.nativeEvent);
    if (editable && (history || isWindowsRedoKey(event.nativeEvent, isMacShortcutHost()))) {
      run(() => { if (history === 'undo') store.undo(); else if (history !== 'ignore') store.redo(); });
      return;
    }
    if (editable && isShortcut(event.nativeEvent, 'save')) { run(() => { void store.save(); }); return; }
    if (!inText && !store.selection.length) {
      if (event.key === 'PageDown' || event.key === 'ArrowRight' || event.key === 'ArrowDown') run(() => store.goTo(store.slideIndex + 1));
      else if (event.key === 'PageUp' || event.key === 'ArrowLeft' || event.key === 'ArrowUp') run(() => store.goTo(store.slideIndex - 1));
      else if (editable && command && key === 'a') run(() => store.select(store.slide.shapes.map((shape) => shape.id)));
      return;
    }
    if (!editable) return;
    if (command && key === 'k') { run(() => { store.endTextEdit(); setAsking(true); }); return; }
    if (command && !event.shiftKey && !event.altKey && ['b', 'i', 'u'].includes(key)) {
      const format = store.textFormat();
      if (format) {
        run(() => store.formatText(key === 'b' ? { bold: !format.bold }
          : key === 'i' ? { italic: !format.italic } : { underline: format.underline ? 'none' : 'sng' }));
      }
      return;
    }
    if (inText) return;
    if (command && key === 'a') { run(() => store.select(store.slide.shapes.map((shape) => shape.id))); return; }
    const step = event.shiftKey ? NUDGE_FAST_PX : NUDGE_PX;
    const nudges = { ArrowLeft: [-step, 0], ArrowRight: [step, 0], ArrowUp: [0, -step], ArrowDown: [0, step] };
    if (nudges[event.key]) run(() => store.nudge(...nudges[event.key]));
    else if (event.key === 'Delete' || event.key === 'Backspace') run(() => store.removeSelection());
    else if (isDismissShortcut(event)) run(() => store.select([]));
    else if (store.selection.length === 1 && (event.key === 'Enter' || event.key === 'F2')) {
      run(() => store.startTextEdit(store.selection[0], null, { selectAll: true }));
    } else if (store.selection.length === 1 && !command && !event.altKey && event.key.length === 1
        && store.startTextEdit(store.selection[0], null, { selectAll: true })) {
      run(() => store.typeText(event.key)); // 选中后直接打字,换掉原来的文字
    }
  };

  const insertPicture = async (file) => {
    if (!file) return;
    try {
      store.insertPicture(await readPicture(file));
    } catch {
      toast({ kind: 'err', text: '这张图片无法插入' });
    }
  };
  const menuActions = [
    { label: '缩小', icon: 'ZoomOut', disabled: zoom <= MIN_ZOOM, onSelect: () => setZoom((value) => Math.max(MIN_ZOOM, value / ZOOM_STEP)) },
    { label: '放大', icon: 'ZoomIn', disabled: zoom >= MAX_ZOOM, onSelect: () => setZoom((value) => Math.min(MAX_ZOOM, value * ZOOM_STEP)) },
    { label: '上一页', icon: 'ArrowUp', disabled: slideIndex <= 0, onSelect: () => store.goTo(slideIndex - 1) },
    { label: '下一页', icon: 'ArrowDown', disabled: slideIndex >= total - 1, onSelect: () => store.goTo(slideIndex + 1) },
  ];
  return (
    <div ref={rootRef} className="ace-slide-editor" data-slide-editor="true" data-editable={editable ? 'true' : 'false'}
      data-desktop-context-menu-delegate={CONTEXT_MENU_DELEGATE} onKeyDown={onKeyDown}>
      {renderMenu(menuActions)}
      <div className="ace-slide-bar" role="toolbar" aria-label="幻灯片">
        {editable && (
          <>
            <SlideButton icon="Undo" label="撤销" disabled={!store.canUndo} onClick={() => store.undo()} />
            <SlideButton icon="Redo" label="重做" disabled={!store.canRedo} onClick={() => store.redo()} />
            <i className="ace-slide-sep" />
            <SlideButton icon="TextBox" label="插入文本框" disabled={!!review} onClick={() => store.insertTextBox('文字')} />
            <SlidePopover label="插入形状" width={156} trigger={<VsIcon name="Shapes" size={16} />}>
              {(close) => (
                <div className="ace-slide-shapes">
                  {SHAPES.map(([geometry, icon, label]) => (
                    <SlideButton key={geometry} icon={icon} label={label} onClick={() => { close(); store.insertShape(geometry); }} />
                  ))}
                </div>
              )}
            </SlidePopover>
            <SlideButton icon="Image" label="插入图片" disabled={!!review} onClick={() => pictureRef.current.click()} />
            <input ref={pictureRef} type="file" accept="image/png,image/jpeg,image/gif" hidden onChange={(event) => {
              const [file] = event.target.files;
              event.target.value = '';
              void insertPicture(file);
            }} />
          </>
        )}
        <span className="ace-slide-bar-space" />
        {editable && <span className="ace-slide-save" role="status" data-state={store.saveState}>{SAVE_LABELS[store.saveState]}</span>}
        <button type="button" className="ace-slide-btn ace-slide-zoom" title="适应窗口" aria-label="适应窗口" onClick={() => setZoom(1)}>
          {Math.round(zoom * 100)}%
        </button>
        <SlideButton icon="SlideNotes" label="备注" pressed={notesOpen} onClick={() => setNotesOpen((open) => !open)} />
        {editable && <SlideButton icon="sliders" label="属性" pressed={inspectorOpen} onClick={() => setInspectorOpen((open) => !open)} />}
      </div>
      <div className="ace-slide-body">
        <SlideRail store={store} />
        <div className="ace-slide-main">
          <div className="ace-slide-canvas">
            <SlideStage store={store} zoom={zoom} onZoomChange={setZoom} asking={asking} onAskingChange={setAsking}
              onAsk={(request) => { void store.askAi(request, sessionId); }} />
            {review && (
              <div className="ace-slide-notice is-bottom" role="region" aria-label="AI 的修改">
                <VsIcon name="AiEdit" size={16} />
                <p>{review.note}</p>
                <div className="ace-slide-compare">
                  <button type="button" aria-pressed={!review.showAfter} onClick={() => store.showReview(false)}>修改前</button>
                  <button type="button" aria-pressed={review.showAfter} onClick={() => store.showReview(true)}>修改后</button>
                </div>
                <button type="button" className="ace-slide-plain" onClick={() => store.settleReview(false)}>放弃</button>
                <button type="button" className="ace-slide-primary" onClick={() => store.settleReview(true)}>保留</button>
              </div>
            )}
            {store.aiJob && (
              <div className="ace-slide-notice is-bottom" role="status">
                <span className="ace-slide-spinner" />
                <p>{store.aiJob.request}</p>
                <button type="button" className="ace-slide-plain" onClick={() => store.cancelAi()}>取消</button>
              </div>
            )}
            {store.conflict ? (
              <div className="ace-slide-notice is-top" role="alert">
                <p>这个文件刚在别处被改过</p>
                <button type="button" className="ace-slide-plain" onClick={() => store.takeTheirs()}>用新的</button>
                <button type="button" className="ace-slide-primary" onClick={() => store.keepMine()}>保留我的</button>
              </div>
            ) : store.error && (
              <div className="ace-slide-notice is-top" role="alert">
                <p>{store.error}</p>
                <SlideButton icon="Close" label="关闭" onClick={() => { store.error = ''; store.emit(); }} />
              </div>
            )}
          </div>
          {notesOpen && (
            <textarea className="ace-slide-notes" aria-label="备注" placeholder="备注" readOnly={!editable}
              value={store.slide.notes ?? ''} onChange={(event) => store.setNotes(event.target.value)} />
          )}
        </div>
        {editable && inspectorOpen && <SlideInspector store={store} />}
      </div>
    </div>
  );
}
