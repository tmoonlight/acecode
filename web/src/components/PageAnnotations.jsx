import { useEffect, useRef, useState } from 'react';
import { createPageAnnotationController } from '../lib/pageAnnotations.js';
import { requestAnnotationSubmit } from '../lib/annotationSubmission.js';
import {
  createPageAnnotationChrome, pageAnnotationChromeConfig, pageAnnotationCommandError, readPageAnnotationTheme,
} from '../lib/pageAnnotationChrome.js';

let chromeClients = 0;

// 批注工具条和卡片画在被批注的网页里(见 lib/pageAnnotationChrome.js),这里负责读状态、
// 下命令,以及替页内界面保存和发送。
export function usePageAnnotations(pageId, nativeState, { sessionId = '', onSaved } = {}) {
  const [snapshot, setSnapshot] = useState({ active: false, pending_count: 0 });
  const [error, setError] = useState('');
  const [working, setWorking] = useState(false);
  const controllerRef = useRef(null);
  const chromeRef = useRef(null);
  const contextRef = useRef({});
  contextRef.current = { sessionId, onSaved };
  const pendingRef = useRef(0);
  useEffect(() => {
    const controller = createPageAnnotationController({ pageId, onChange: next => setSnapshot({ ...next, pageId }) });
    const chrome = createPageAnnotationChrome({
      controller,
      client: `${Date.now().toString(36)}-${++chromeClients}`,
      readConfig: (current, state) => pageAnnotationChromeConfig({
        snapshot: current, sessionId: contextRef.current.sessionId, theme: readPageAnnotationTheme(), ...state,
      }),
      submit: () => requestAnnotationSubmit(contextRef.current.sessionId),
      onSaved: next => contextRef.current.onSaved?.(next),
    });
    controllerRef.current = controller;
    chromeRef.current = chrome;
    setSnapshot({ ...controller.getSnapshot(), pageId });
    setError('');
    setWorking(false);
    pendingRef.current = 0;
    return () => {
      chrome.dispose();
      controller.dispose();
      controllerRef.current = null;
      chromeRef.current = null;
    };
  }, [pageId]);
  useEffect(() => { controllerRef.current?.observe(nativeState); }, [nativeState, pageId]);
  useEffect(() => {
    if (!snapshot.active) return undefined;
    let cancelled = false;
    let timer;
    const controller = controllerRef.current;
    const poll = async () => {
      const result = await controller.command('read');
      if (cancelled) return;
      // 一次读取失败（断网、页面正在导航）不能让轮询停下：停一次，页面上的
      // 点击就再也开不出浮窗。失败退避重试，成功即清掉错误提示。
      if (result?.ok === false) {
        setError('无法读取网页批注，正在重试');
        timer = setTimeout(poll, 1000);
        return;
      }
      setError(current => (current ? '' : current));
      void chromeRef.current?.tick();
      // 卡片开着时读得勤一点:用户按下保存后要等这一次读取才真正落库。
      timer = setTimeout(poll, controller.getSnapshot().popup ? 100 : 200);
    };
    timer = setTimeout(poll, 200);
    return () => { cancelled = true; clearTimeout(timer); };
  }, [pageId, snapshot.active, snapshot.document_id]);
  // 主界面的菜单(页签右键、工具栏更多)浮在网页上时,暂停页内的选中外框和悬停卡片。
  useEffect(() => {
    if (!snapshot.active) return undefined;
    const controller = controllerRef.current;
    if (!controller) return undefined;
    let suspended = false;
    let frame = 0;
    let disposed = false;
    const suspend = (next) => {
      if (next === suspended) return;
      suspended = next;
      void controller.command('set_modal_suspended', { enabled: next });
    };
    const menuOpen = () => Array.from(document.querySelectorAll('[role="menu"]')).some((menu) => (
      menu.getAttribute('aria-hidden') !== 'true' && (menu.getClientRects?.().length || 0) > 0
    ));
    const schedule = () => {
      if (frame || disposed) return;
      frame = requestAnimationFrame(() => {
        frame = 0;
        if (!disposed) suspend(menuOpen());
      });
    };
    const observer = new MutationObserver(schedule);
    observer.observe(document.body, {
      childList: true,
      subtree: true,
      attributes: true,
      attributeFilter: ['aria-hidden', 'hidden', 'role', 'style'],
    });
    schedule();
    return () => {
      disposed = true;
      observer.disconnect();
      if (frame) cancelAnimationFrame(frame);
      suspend(false);
    };
  }, [pageId, snapshot.active, snapshot.document_id]);
  const command = async (action, fields) => {
    const controller = controllerRef.current;
    const chrome = chromeRef.current;
    if (!controller) return { ok: false };
    pendingRef.current += 1;
    setWorking(true);
    setError('');
    const result = await controller.command(action, action === 'start' ? { ...chrome.startFields(), ...fields } : fields);
    if (controllerRef.current === controller) {
      if (action === 'start') chrome.started(result);
      pendingRef.current -= 1;
      setWorking(pendingRef.current > 0);
      if (result?.ok === false) setError(pageAnnotationCommandError(result.error));
    }
    return result;
  };
  return {
    snapshot: snapshot.pageId === pageId ? snapshot : { active: false, pending_count: 0 },
    command, working, error,
    captured: () => chromeRef.current?.captured(),
  };
}
