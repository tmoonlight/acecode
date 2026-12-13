// 右侧文件树接收系统文件拖入的交互(规则与平台差异见 fileTreeExternalDrop.js 开头)。
// 返回给树容器的四个拖放事件、当前高亮的目标文件夹、复制中 / 失败的状态和重名确认。
import { useCallback, useEffect, useRef, useState } from 'react';
import { ApiError } from './api.js';
import { requestDesktopFileDropFocus } from './composerCaretRestore.js';
import { postWindowsNativeFilesystemDrop } from './desktopNativeFilesystemDrop.js';
import {
  desktopHostOs,
  localPathsFromDropPayload,
  localPathsFromUriList,
  nativeFileDropEnabled,
  uriListFromTransfer,
} from './desktopFilesystemTransfer.js';
import {
  claimPendingDrop,
  dataTransferHasExternalFiles,
  FILE_TREE_EXTERNAL_DROP_CLAIM_MS,
  FILE_TREE_EXTERNAL_DROP_EXPAND_MS,
  FILE_TREE_EXTERNAL_DROP_LEAVE_MS,
  fileImportFailureMessage,
  fileTreeExternalDropTargetFrom,
  registerNativeFileTreeDrop,
  registerWindowsFileTreeClaim,
  summarizeFileImport,
} from './fileTreeExternalDrop.js';
import { useStableCallback } from './useStableCallback.js';

const HOST_OS = desktopHostOs();
const NATIVE_FILE_DROP = nativeFileDropEnabled();
// macOS 的系统拖放由 WKWebView 原生层接走,网页不能取消 dragover(否则原生层拿不到这次放下);
// Windows 要取消才收得到 drop,Linux 靠 drop 事件里的 uri-list。与输入框同一条规则。
const DOM_DROP = !NATIVE_FILE_DROP || HOST_OS === 'windows';
const noPathMessage = () => '拿不到这些文件在本机的位置';

export function useFileTreeExternalDrop({
  enabled,
  api,
  cwd,
  treeRef,
  expandedDirs,
  onExpandDir,
  onImported,
}) {
  const [targetDir, setTargetDir] = useState(null);
  const [pendingImports, setPendingImports] = useState(0);
  const [error, setError] = useState('');
  const [conflict, setConflict] = useState(null);
  const enabledRef = useRef(enabled);
  enabledRef.current = enabled;
  const expandedRef = useRef(expandedDirs);
  expandedRef.current = expandedDirs;
  // 复制一次一批按顺序进行:上一批还没完(或正等着回答重名)时又拖进来的,排在后面。
  const queueRef = useRef(Promise.resolve());
  const conflictAnswerRef = useRef(null);
  // 这棵树此刻有没有悬停状态。离开时看它而不看事件:Windows 旧版运行时的路由合成的
  // dragleave 不带 dataTransfer。
  const hoveringRef = useRef(false);
  const leaveTimerRef = useRef(0);
  const expandTimerRef = useRef(0);
  const expandKeyRef = useRef(null);
  const pendingRef = useRef(null);
  const claimTimerRef = useRef(0);

  const stopExpandTimer = () => {
    clearTimeout(expandTimerRef.current);
    expandTimerRef.current = 0;
    expandKeyRef.current = null;
  };

  const clearHover = useStableCallback(() => {
    hoveringRef.current = false;
    clearTimeout(leaveTimerRef.current);
    leaveTimerRef.current = 0;
    stopExpandTimer();
    setTargetDir(null);
  });

  useEffect(() => () => {
    clearTimeout(leaveTimerRef.current);
    clearTimeout(expandTimerRef.current);
    clearTimeout(claimTimerRef.current);
  }, []);

  useEffect(() => {
    if (!enabled) clearHover();
  }, [enabled, clearHover]);

  // 先按 ask 发;有重名就弹框,等用户回答后带上选择重发,取消就到此为止。
  const importBatch = async (targetCwd, dir, sources) => {
    let policy = 'ask';
    for (;;) {
      try {
        const result = await api.importFiles(targetCwd, dir, sources, policy);
        const summary = summarizeFileImport(result?.items);
        if (summary.failures.length > 0) setError(fileImportFailureMessage(summary.failures));
        onImported?.({ dir, ...summary });
        return;
      } catch (err) {
        const conflicts = err instanceof ApiError && err.status === 409 ? err.body?.conflicts : null;
        if (policy !== 'ask' || !Array.isArray(conflicts) || conflicts.length === 0) {
          setError(err instanceof ApiError && err.status === 403 ? '这里不能拖入文件' : '复制失败');
          return;
        }
        const answer = await new Promise((resolve) => {
          conflictAnswerRef.current = resolve;
          setConflict({ dir, conflicts });
        });
        setConflict(null);
        if (answer !== 'replace' && answer !== 'keep_both') return;
        policy = answer;
      }
    }
  };

  const runImport = useStableCallback((dir, paths) => {
    const sources = Array.from(paths || []).filter(Boolean);
    if (sources.length === 0) {
      setError(noPathMessage());
      return;
    }
    const targetCwd = cwd;
    setError('');
    setPendingImports((count) => count + 1);
    queueRef.current = queueRef.current
      .then(() => importBatch(targetCwd, dir, sources))
      .catch(() => setError('复制失败'))
      .finally(() => setPendingImports((count) => Math.max(0, count - 1)));
  });

  const accept = useStableCallback((dir, paths) => {
    // 系统拖放结束时前台还是资源管理器 / 访达,重名确认框要能直接按键操作。
    requestDesktopFileDropFocus();
    runImport(dir, localPathsFromDropPayload(paths, HOST_OS));
  });

  // 悬停:命中可接收的树就高亮目标文件夹;停在收起的文件夹行上一会儿就展开它。
  const hover = (event) => {
    if (!enabledRef.current || !dataTransferHasExternalFiles(event.dataTransfer)) return false;
    const target = fileTreeExternalDropTargetFrom(event.target);
    if (!target) return false;
    hoveringRef.current = true;
    clearTimeout(leaveTimerRef.current);
    leaveTimerRef.current = 0;
    setTargetDir((prev) => (prev === target.dir ? prev : target.dir));
    const expandKey = target.folderRow && !expandedRef.current?.has(target.dir) ? target.dir : null;
    if (expandKey !== expandKeyRef.current) {
      stopExpandTimer();
      if (expandKey !== null) {
        expandKeyRef.current = expandKey;
        expandTimerRef.current = setTimeout(() => {
          expandKeyRef.current = null;
          onExpandDir?.(expandKey);
        }, FILE_TREE_EXTERNAL_DROP_EXPAND_MS);
      }
    }
    // 不让外层的整栏「拖到这里添加到对话」接着处理同一次拖动。
    event.stopPropagation();
    if (DOM_DROP) {
      event.preventDefault();
      try { event.dataTransfer.dropEffect = 'copy'; } catch { /* 合成事件只读 */ }
    }
    return true;
  };

  const onDragEnter = useStableCallback((event) => { hover(event); });
  const onDragOver = useStableCallback((event) => { hover(event); });
  const onDragLeave = useStableCallback((event) => {
    if (!enabledRef.current || !hoveringRef.current) return;
    event.stopPropagation();
    clearTimeout(leaveTimerRef.current);
    leaveTimerRef.current = setTimeout(clearHover, FILE_TREE_EXTERNAL_DROP_LEAVE_MS);
  });
  const onDrop = useStableCallback((event) => {
    if (!enabledRef.current || !dataTransferHasExternalFiles(event.dataTransfer)) return;
    const target = fileTreeExternalDropTargetFrom(event.target);
    if (!target) return;
    clearHover();
    // macOS:路径由原生层带坐标送来(下面登记的坐标接收函数),这里什么都不做。
    if (!DOM_DROP) return;
    // 不阻止冒泡:树不在对话栏的拖放范围里,冒到 window 的只有输入框「拖动结束就复位」的兜底,
    // 拖动途中经过对话栏留下的高亮要靠它清掉。
    event.preventDefault();
    if (NATIVE_FILE_DROP && HOST_OS === 'windows') {
      clearTimeout(claimTimerRef.current);
      pendingRef.current = { dir: target.dir, ts: Date.now() };
      if (!postWindowsNativeFilesystemDrop(event.dataTransfer)) {
        pendingRef.current = null;
        setError(noPathMessage());
        return;
      }
      // 桌面壳一般几十毫秒内送回路径;过了认领时限还没来,多半是拖进来的东西没有本机文件
      // (压缩包里的项目、邮件附件这类虚拟文件)。
      claimTimerRef.current = setTimeout(() => {
        if (!pendingRef.current) return;
        pendingRef.current = null;
        setError(noPathMessage());
      }, FILE_TREE_EXTERNAL_DROP_CLAIM_MS + 200);
      return;
    }
    accept(target.dir, localPathsFromUriList(uriListFromTransfer(event.dataTransfer), HOST_OS));
  });

  // Windows 新版 WebView2:桌面壳送回路径时不带坐标,凭上面 drop 时记下的落点认领。
  // 页面上任何一次 drop 先在捕获阶段清掉旧落点,树自己的 drop 随后再记新的:这样落在
  // 输入框上的那一批路径不会被树上一次没认领成的落点接走。
  useEffect(() => {
    if (!enabled || !NATIVE_FILE_DROP || HOST_OS !== 'windows') return undefined;
    const forgetPending = () => { pendingRef.current = null; };
    window.addEventListener('drop', forgetPending, true);
    const unregister = registerWindowsFileTreeClaim((paths) => {
      const pending = claimPendingDrop(pendingRef.current);
      if (!pending) return false;
      pendingRef.current = null;
      clearTimeout(claimTimerRef.current);
      accept(pending.dir, paths);
      return true;
    });
    return () => {
      window.removeEventListener('drop', forgetPending, true);
      unregister();
    };
  }, [enabled, accept]);

  // macOS / Windows 旧版运行时:原生层按松手坐标路由过来,命中的元素决定目标文件夹。
  useEffect(() => {
    const tree = treeRef.current;
    if (!enabled || !NATIVE_FILE_DROP || !tree) return undefined;
    return registerNativeFileTreeDrop(tree, ({ paths, element }) => {
      clearHover();
      const target = fileTreeExternalDropTargetFrom(element);
      if (target) accept(target.dir, paths);
    });
  }, [enabled, cwd, treeRef, accept, clearHover]);

  const resolveConflict = useStableCallback((answer) => {
    const resolve = conflictAnswerRef.current;
    conflictAnswerRef.current = null;
    resolve?.(answer);
  });

  const dismissError = useCallback(() => setError(''), []);

  return {
    targetDir,
    busy: pendingImports > 0 && !conflict,
    error,
    dismissError,
    conflict,
    resolveConflict,
    dropProps: enabled ? { onDragEnter, onDragOver, onDragLeave, onDrop } : {},
  };
}
