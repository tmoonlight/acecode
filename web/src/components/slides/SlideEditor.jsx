// 文件详情里的幻灯片编辑器(docs/slides.md)。桌面版里工作区内的 .pptx 可以直接改,其它情况只读显示。
import { useEffect, useRef, useState, useSyncExternalStore } from 'react';
import '../../styles/slide-editor.css';
import { CONTEXT_MENU_DELEGATE_EVENT, openDesktopContextMenu } from '../../lib/desktopContextMenu.js';
import { getToken } from '../../lib/auth.js';
import { editingHistoryAction } from '../../lib/editingHistoryShortcuts.js';
import { isWindowsRedoKey } from '../../lib/htmlPageFrame.js';
import {
  canGroup, canPaste, canUngroup, copySelection, cutSelection, duplicate, group, isSlideClipboard, paste, replacePicture, selectedMember, ungroup,
} from '../../lib/slides/actions.js';
import { rectBounds, shapeRect, unionRects } from '../../lib/slides/geometry.js';
import { allShapes } from '../../lib/slides/versions.js';
import { pinSlideSelection } from '../../lib/slides/selectionContext.js';
import { showSource } from '../../lib/slides/showSource.js';
import { slideDocuments } from '../../lib/slides/slideDocuments.js';
import { isDismissShortcut, isMacShortcutHost, isShortcut } from '../../lib/shortcutBindings.js';
import { useWorkbenchState } from '../../lib/useWorkbenchState.js';
import { VsIcon } from '../Icon.jsx';
import { toast } from '../Toast.jsx';
import { SlideChartDialog } from './SlideChartDialog.jsx';
import { SlideButton, SlidePopover } from './SlideControls.jsx';
import { SlideInsert } from './SlideInsert.jsx';
import { SlideInspector } from './SlideInspector.jsx';
import { SlideRail } from './SlideRail.jsx';
import { SlideShow } from './SlideShow.jsx';
import { MAX_ZOOM, MIN_ZOOM, SlideStage } from './SlideStage.jsx';

const CHECK_INTERVAL_MS = 2000;
const CONTEXT_MENU_DELEGATE = 'slide-editor';
const ZOOM_STEP = 1.25;
const NUDGE_PX = 1;
const NUDGE_FAST_PX = 10;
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

// 别处改了哪几页。
function outsideLabel(slides) {
  const numbers = slides.map((item) => item.index + 1);
  return numbers.length > 4 ? `${numbers.length} 页刚被修改` : `第 ${numbers.join('、')} 页刚被修改`;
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
  const replaceRef = useRef(null);
  const fieldKey = `${store.cwd}:${store.path}`;
  const [savedSlide, setSavedSlide] = useWorkbenchState(owner, `slideIndex:${fieldKey}`, 0);
  const [notesOpen, setNotesOpen] = useWorkbenchState(owner, 'slideNotesOpen', false);
  const [inspectorOpen, setInspectorOpen] = useWorkbenchState(owner, 'slideInspectorOpen', false);
  const [zoom, setZoom] = useState(1);
  const [asking, setAsking] = useState(''); // 浮动工具栏正在写什么:'ai' 或 'note'
  const [cropping, setCropping] = useState(false);
  const [chart, setChart] = useState(null); // 正在改数据的图表
  const [show, setShow] = useState(null); // 正在放映:{ source, start, welcome }
  const [pins, setPins] = useState([]); // 写过的批注:{ number, note, part, shapes, ids, generation },AI 改过文件后清掉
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
  useEffect(() => { setAsking(''); setCropping(false); }, [selectionKey, slideIndex]);
  const answered = ready && !!store.outside;
  useEffect(() => { if (answered) setPins([]); }, [answered]);

  const addToChat = (note = '') => {
    if (pinSlideSelection(store, sourcePath || store.path, note)) return true;
    toast({ kind: 'err', text: '输入框当前不可用' });
    return false;
  };
  // 批注连同所指的内容放进对话输入框;可以连着批好几处,一起发。
  const annotate = (note) => {
    const place = store.describePlace();
    const ids = store.selection;
    if (!addToChat(note)) return;
    setPins((list) => [...list, { ...place, ids, generation: store.generation, number: (list.at(-1)?.number ?? 0) + 1, note }]);
    store.select([]);
  };

  // 先存好再放:动画从文件里读,观众窗口打开的也是文件。没存上也照样放,只是刚改的那点动画不准。
  const present = async (start) => {
    if (show || store.busy) return;
    store.finishTextEdit();
    store.presenting = true; // 放映期间不换内容
    // 先盖住屏幕、要全屏:等存盘的时候用户的单击已经不算数了。
    setShow({ source: null, start: start ?? 0, welcome: { token: getToken(), cwd: store.cwd, path: store.path } });
    await store.save();
    const { deck, snapshot: { slides } } = store;
    const source = await showSource(store.api, store.cwd, store.path, { deck, slides, saved: store.inFile().slides });
    const first = Math.max(0, start ?? source.playback.findIndex((slide) => !slide.hidden));
    setShow((current) => current && { ...current, source, start: first });
  };
  const endShow = (slide) => {
    setShow(null);
    store.presenting = false;
    store.goTo(slide);
    void store.checkRevision();
  };
  useEffect(() => () => { store.presenting = false; }, [store]);

  useEffect(() => {
    const onDelegate = (event) => {
      const { detail } = event;
      if (detail.handled || detail.name !== CONTEXT_MENU_DELEGATE || !rootRef.current?.contains(detail.element)) return;
      const thumb = detail.target?.closest?.('[data-slide-index]');
      const items = [];
      if (thumb) {
        const index = Number(thumb.dataset.slideIndex);
        store.goTo(index);
        items.push({ id: 'slide_show', label: '从这一页放映', group: 'slides-show', onSelect: () => { void present(index); } });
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
          { id: 'slide_ai', label: '让 AI 改', group: 'slide-ai', onSelect: () => setAsking('ai') },
          { id: 'slide_quote', label: '引用', group: 'slide-ai', onSelect: () => addToChat() },
          { id: 'slide_note', label: '批注', group: 'slide-ai', onSelect: () => setAsking('note') },
          ...(selectedMember(store) ? [] : [
            { id: 'slide_copy', label: '复制一份', group: 'slide-copy', onSelect: () => { void duplicate(store); } },
            ...(canGroup(store.selectedShapes) ? [{ id: 'slide_group', label: '组合', group: 'slide-copy', onSelect: () => { void group(store); } }] : []),
            ...(canUngroup(store.selectedShapes) ? [{ id: 'slide_ungroup', label: '取消组合', group: 'slide-copy', onSelect: () => { void ungroup(store); } }] : []),
            { id: 'slide_front', label: '移到最前', group: 'slide-order', onSelect: () => store.reorderSelection('front') },
            { id: 'slide_back', label: '移到最后', group: 'slide-order', onSelect: () => store.reorderSelection('back') },
          ]),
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
    if (event.key === 'F5' && !event.ctrlKey && !event.metaKey && !event.altKey) { // 与 PowerPoint 相同:F5 从头放,Shift+F5 从当前页
      event.preventDefault();
      event.stopPropagation();
      void present(event.shiftKey ? slideIndex : undefined);
      return;
    }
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
    if (command && key === 'k') { run(() => { store.endTextEdit(); setAsking('ai'); }); return; }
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
    if (command && !event.altKey && key === 'd' && !selectedMember(store)) { run(() => { void duplicate(store); }); return; }
    if (command && !event.altKey && key === 'g') {
      run(() => {
        if (event.shiftKey ? canUngroup(store.selectedShapes) : canGroup(store.selectedShapes)) void (event.shiftKey ? ungroup : group)(store);
      });
      return;
    }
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

  // 复制、剪切、粘贴走浏览器自己的剪贴板事件:贴进来的可能是图片、文字,也可能是刚才复制的形状。
  const inField = (event) => !!event.target.closest?.('input, textarea');
  const onCopy = (event, cut = false) => {
    if (!editable || inField(event) || store.review || selectedMember(store)) return;
    const token = (cut ? cutSelection : copySelection)(store);
    if (!token) return;
    event.preventDefault();
    event.clipboardData.setData('text/plain', token);
  };
  const onPaste = (event) => {
    if (!editable || inField(event) || store.review) return;
    const picture = [...event.clipboardData.files].find((file) => /^image\/(png|jpeg|gif)$/.test(file.type));
    const text = event.clipboardData.getData('text/plain');
    if (!picture && !text.trim()) return;
    event.preventDefault();
    if (canPaste(text)) void paste(store);
    else if (picture) void insertPicture(picture);
    else if (!isSlideClipboard(text)) store.insertTextBox(text.trim());
  };

  const insertPicture = async (file) => {
    if (!file) return;
    try {
      store.insertPicture(await readPicture(file));
    } catch {
      toast({ kind: 'err', text: '这张图片无法插入' });
    }
  };
  // 整份重新读过之后页面上的 id 会变,改按文件里的编号找。
  const shownPins = pins.flatMap((pin) => {
    const same = pin.generation === store.generation;
    if (!same && pin.part !== store.slide.sourcePartPath) return [];
    const rects = allShapes(store.slide).filter((shape) => (same ? pin.ids.includes(shape.id) : pin.shapes.includes(shape.sourceId))).map((shape) => rectBounds(shapeRect(shape)));
    return rects.length ? [{ ...pin, rect: unionRects(rects) }] : [];
  });
  const menuActions = [
    { label: '缩小', icon: 'ZoomOut', disabled: zoom <= MIN_ZOOM, onSelect: () => setZoom((value) => Math.max(MIN_ZOOM, value / ZOOM_STEP)) },
    { label: '放大', icon: 'ZoomIn', disabled: zoom >= MAX_ZOOM, onSelect: () => setZoom((value) => Math.min(MAX_ZOOM, value * ZOOM_STEP)) },
    { label: '上一页', icon: 'ArrowUp', disabled: slideIndex <= 0, onSelect: () => store.goTo(slideIndex - 1) },
    { label: '下一页', icon: 'ArrowDown', disabled: slideIndex >= total - 1, onSelect: () => store.goTo(slideIndex + 1) },
  ];
  return (
    <div ref={rootRef} className="ace-slide-editor" data-slide-editor="true" data-editable={editable ? 'true' : 'false'}
      data-desktop-context-menu-delegate={CONTEXT_MENU_DELEGATE} data-busy={store.busy ? 'true' : undefined}
      onKeyDown={onKeyDown} onCopy={onCopy} onCut={(event) => onCopy(event, true)} onPaste={onPaste}>
      {renderMenu(menuActions)}
      <div className="ace-slide-bar" role="toolbar" aria-label="幻灯片">
        {editable && (
          <>
            <SlideButton icon="Undo" label="撤销" disabled={!store.canUndo} onClick={() => store.undo()} />
            <SlideButton icon="Redo" label="重做" disabled={!store.canRedo} onClick={() => store.redo()} />
            <i className="ace-slide-sep" />
            <SlideInsert store={store} onPicture={(file) => { void insertPicture(file); }} />
            <input ref={replaceRef} type="file" accept="image/png,image/jpeg,image/gif" hidden onChange={(event) => {
              const [file] = event.target.files;
              event.target.value = '';
              if (file) readPicture(file).then((item) => replacePicture(store, `data:${item.contentType};base64,${item.base64}`), () => toast({ kind: 'err', text: '这张图片无法插入' }));
            }} />
          </>
        )}
        <span className="ace-slide-bar-space" />
        {editable && <span className="ace-slide-save" role="status" data-state={store.saveState}>{SAVE_LABELS[store.saveState]}</span>}
        <button type="button" className="ace-slide-btn ace-slide-zoom" title="适应窗口" aria-label="适应窗口" onClick={() => setZoom(1)}>
          {Math.round(zoom * 100)}%
        </button>
        <SlideButton icon="PlaySlides" label="从当前页放映" onClick={() => { void present(slideIndex); }} />
        <SlideButton icon="SlideNotes" label="备注" pressed={notesOpen} onClick={() => setNotesOpen((open) => !open)} />
        {editable && <SlideButton icon="sliders" label="属性" pressed={inspectorOpen} onClick={() => setInspectorOpen((open) => !open)} />}
      </div>
      <div className="ace-slide-body">
        <SlideRail store={store} />
        <div className="ace-slide-main">
          <div className="ace-slide-canvas">
            <SlideStage store={store} zoom={zoom} onZoomChange={setZoom} asking={asking} onAskingChange={setAsking}
              onAsk={(text, kind) => { if (kind === 'note') annotate(text); else void store.askAi(text, sessionId); }}
              onQuote={() => addToChat()} cropping={cropping} onCroppingChange={setCropping} onEditChart={setChart} onReplacePicture={() => replaceRef.current.click()}
              pins={shownPins} />
            {review && (
              <div className="ace-slide-notice is-bottom" role="region" aria-label="AI 的修改">
                <VsIcon name="AiEdit" size={16} />
                <p>{review.note}</p>
                {review.items.length > 1 && (
                  <SlidePopover label="逐条取舍" width={280} trigger={`${review.items.filter((item) => item.on).length} / ${review.items.length}`}>
                    {() => (
                      <div className="ace-slide-checks">
                        {review.items.map((item, i) => (
                          <label key={i}>
                            <input type="checkbox" checked={item.on} onChange={() => store.toggleReviewItem(i)} />
                            <span>{item.name}</span><em>{item.about}</em>
                          </label>
                        ))}
                      </div>
                    )}
                  </SlidePopover>
                )}
                <div className="ace-slide-compare">
                  <button type="button" aria-pressed={!review.showAfter} onClick={() => store.showReview(false)}>修改前</button>
                  <button type="button" aria-pressed={review.showAfter} onClick={() => store.showReview(true)}>修改后</button>
                </div>
                <button type="button" className="ace-slide-plain" onClick={() => store.settleReview(false)}>放弃</button>
                <button type="button" className="ace-slide-primary" onClick={() => store.settleReview(true)}>保留</button>
              </div>
            )}
            {store.outside && !review && (
              <div className="ace-slide-notice is-bottom" role="region" aria-label="刚被修改">
                <p>{outsideLabel(store.outside.slides)}</p>
                <div className="ace-slide-compare">
                  <button type="button" aria-pressed={store.outside.showBefore} onClick={() => store.showOutside(true)}>修改前</button>
                  <button type="button" aria-pressed={!store.outside.showBefore} onClick={() => store.showOutside(false)}>修改后</button>
                </div>
                {editable && <button type="button" className="ace-slide-plain" onClick={() => store.revertOutside()}>退回</button>}
                <SlideButton icon="Close" label="关闭" onClick={() => store.dismissOutside()} />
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
      {show && <SlideShow {...show} onExit={endShow} />}
      {chart && <SlideChartDialog store={store} shape={chart} onClose={() => setChart(null)} />}
    </div>
  );
}
