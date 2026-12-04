// 共享会话页的数据:历史分页、实时进展、向对方会话提问。
//
// 网页只和本机 daemon 通信(/api/peers/<id>/…、/ws/peers/<id>),由 daemon 代连对方。
// 能做的只有三件事:读记录、收实时提示、发 ask_start / ask_stop。没有发消息给对方
// 主会话、审批、中止这些入口 —— 对方的会话不归这边管。

import { useEffect, useRef, useState } from 'react';
import { sanitizeSharedHistoryPage, sharedQuestionQuota } from './sharedSessionMessages.js';
import { EMPTY_SHARED_HISTORY, mergeSharedTail, prependSharedPage } from './sharedSessionState.js';
import { notifySharedTasksChanged, sharedTaskIsActive } from './sharedTasks.js';
import { useStableCallback } from './useStableCallback.js';

const RELOAD_DEBOUNCE_MS = 100;
const ACTIVITY_WINDOW_MS = 15000;
const RECONNECT_DELAYS_MS = [2000, 5000, 10000];
const MAX_DISCUSSION_TURNS = 10;

export const SHARED_SESSION_NOTICE = Object.freeze({
  LOAD_FAILED: 'load_failed',
  DISCONNECTED: 'disconnected',
  INVALID: 'invalid',
  ASK_FAILED: 'ask_failed',
  READ_ONLY: 'read_only',
});

export function useSharedSessionTranscript({ api, peer }) {
  const peerId = peer?.id || '';
  const [history, setHistory] = useState(EMPTY_SHARED_HISTORY);
  const [loadState, setLoadState] = useState('loading');
  const [pagingState, setPagingState] = useState('idle');
  const [liveText, setLiveText] = useState('');
  const [recentActivity, setRecentActivity] = useState(false);
  const [connected, setConnected] = useState(false);
  const [allowQuestions, setAllowQuestions] = useState(peer?.allow_questions === true);
  const [quota, setQuota] = useState(null);
  const [notice, setNotice] = useState('');
  const [discussion, setDiscussion] = useState([]);
  const [activeQuestion, setActiveQuestion] = useState('');
  const [answer, setAnswer] = useState('');
  const [asking, setAsking] = useState(false);
  const [restoredQuestion, setRestoredQuestion] = useState({ text: '', sequence: 0 });
  const socketRef = useRef(null);
  const activeQuestionRef = useRef('');
  const historyRef = useRef(history);
  historyRef.current = history;
  const scopeRef = useRef(0);
  const reconnectRef = useRef(null);

  const attachmentUrl = useStableCallback((attachmentId) => api.peerAttachmentUrl(peerId, attachmentId));

  useEffect(() => {
    const scope = ++scopeRef.current;
    const live = () => scopeRef.current === scope;
    let reloadTimer = null;
    let activityTimer = null;
    let quotaTimer = null;
    let reconnectTimer = null;
    let reconnectAttempt = 0;
    let reloadSequence = 0;

    setHistory(EMPTY_SHARED_HISTORY);
    setLoadState(peerId ? 'loading' : 'error');
    setPagingState('idle');
    setLiveText(''); setRecentActivity(false); setConnected(false);
    setAllowQuestions(peer?.allow_questions === true);
    setQuota(null); setNotice('');
    setDiscussion([]); setActiveQuestion(''); setAnswer(''); setAsking(false);
    activeQuestionRef.current = '';
    if (!peerId) return undefined;

    const applyQuota = (frame) => {
      const next = sharedQuestionQuota(frame);
      if (!next) return;
      setQuota(next);
      clearTimeout(quotaTimer);
      if (next.resetsAtMs) {
        quotaTimer = setTimeout(() => { if (live()) setQuota(null); }, Math.max(0, next.resetsAtMs - Date.now()));
      }
    };
    const markActivity = () => {
      setRecentActivity(true);
      clearTimeout(activityTimer);
      activityTimer = setTimeout(() => { if (live()) setRecentActivity(false); }, ACTIVITY_WINDOW_MS);
    };
    const reload = async () => {
      const sequence = ++reloadSequence;
      try {
        const page = sanitizeSharedHistoryPage(await api.peerMessages(peerId), { attachmentUrl });
        if (!live() || sequence !== reloadSequence) return;
        setHistory((previous) => mergeSharedTail(previous, page));
        setLiveText('');
        setLoadState('loaded');
        setNotice((current) => (current === SHARED_SESSION_NOTICE.LOAD_FAILED ? '' : current));
      } catch {
        if (!live() || sequence !== reloadSequence) return;
        setLoadState((current) => (current === 'loaded' ? current : 'error'));
        setNotice(SHARED_SESSION_NOTICE.LOAD_FAILED);
        notifySharedTasksChanged();
      }
    };
    const scheduleReload = () => {
      clearTimeout(reloadTimer);
      reloadTimer = setTimeout(reload, RELOAD_DEBOUNCE_MS);
    };
    const failActiveQuestion = () => {
      setAsking(false);
      const pending = activeQuestionRef.current;
      activeQuestionRef.current = '';
      setActiveQuestion('');
      setAnswer('');
      // 没发出去的问题退回输入框,不让用户重打一遍。
      if (pending) setRestoredQuestion((previous) => ({ text: pending, sequence: previous.sequence + 1 }));
    };

    const connect = () => {
      if (!live()) return;
      const socket = api.peerSocket(peerId);
      socketRef.current = socket;
      socket.onmessage = (event) => {
        if (!live() || socketRef.current !== socket) return;
        let frame;
        try { frame = JSON.parse(event.data); } catch { return; }
        if (!frame || typeof frame !== 'object') return;
        if (frame.type === 'hello') {
          reconnectAttempt = 0;
          setConnected(true);
          setAllowQuestions(frame.allow_questions === true);
          setQuota(null);
          setNotice((current) => (current === SHARED_SESSION_NOTICE.DISCONNECTED ? '' : current));
          applyQuota(frame);
        } else if (frame.type === 'changed') {
          // changed 在订阅成功和回合结束时也会来,不算「对方正在跑」的证据。
          scheduleReload();
        } else if (frame.type === 'token') {
          markActivity();
          if (typeof frame.text === 'string') setLiveText((current) => current + frame.text);
        } else if (frame.type === 'progress') {
          markActivity();
        } else if (frame.type === 'ask_delta') {
          const delta = typeof frame.text === 'string' ? frame.text : '';
          setAnswer((current) => (frame.reset ? '' : current) + delta);
        } else if (frame.type === 'ask_done') {
          const question = activeQuestionRef.current;
          activeQuestionRef.current = '';
          setDiscussion((previous) => [...previous, {
            question,
            answer: typeof frame.answer === 'string' ? frame.answer : '',
          }].slice(-MAX_DISCUSSION_TURNS));
          setAnswer(''); setActiveQuestion(''); setAsking(false);
          if (frame.error) setNotice(SHARED_SESSION_NOTICE.ASK_FAILED);
          applyQuota(frame);
        } else if (frame.type === 'error') {
          failActiveQuestion();
          if (frame.error === 'daily_limit') applyQuota(frame);
          else if (frame.error === 'read_only') {
            setAllowQuestions(false);
            setNotice(SHARED_SESSION_NOTICE.READ_ONLY);
          } else setNotice(SHARED_SESSION_NOTICE.ASK_FAILED);
        }
      };
      socket.onclose = async () => {
        if (!live() || socketRef.current !== socket) return;
        socketRef.current = null;
        setConnected(false);
        failActiveQuestion();
        // 断开可能是对方撤销了分享:先问本机 daemon 这条连接还算不算数,
        // 失效的不再重连,侧栏那一行也跟着拿掉。
        let stillActive = true;
        try {
          const peers = (await api.listPeers())?.peers || [];
          stillActive = peers.some((item) => item.id === peerId && sharedTaskIsActive(item));
        } catch { /* 查不到就当还有效,走重连 */ }
        if (!live()) return;
        notifySharedTasksChanged();
        if (!stillActive) { setNotice(SHARED_SESSION_NOTICE.INVALID); return; }
        setNotice(SHARED_SESSION_NOTICE.DISCONNECTED);
        if (reconnectAttempt < RECONNECT_DELAYS_MS.length) {
          reconnectTimer = setTimeout(connect, RECONNECT_DELAYS_MS[reconnectAttempt]);
          reconnectAttempt += 1;
        }
      };
    };
    reconnectRef.current = () => {
      if (!live() || socketRef.current) return;
      clearTimeout(reconnectTimer);
      reconnectAttempt = 0;
      setNotice('');
      connect();
      void reload();
    };

    void reload();
    connect();
    return () => {
      scopeRef.current += 1;
      clearTimeout(reloadTimer); clearTimeout(activityTimer);
      clearTimeout(quotaTimer); clearTimeout(reconnectTimer);
      reconnectRef.current = null;
      const socket = socketRef.current;
      socketRef.current = null;
      socket?.close();
    };
    // attachmentUrl 是稳定回调;peer 的其它字段变化(标题等)不该重建连接。
    // eslint-disable-next-line react-hooks/exhaustive-deps
  }, [api, peerId]);

  const loadEarlier = useStableCallback(async () => {
    const cursor = historyRef.current.before;
    if (!peerId || !cursor || !historyRef.current.hasMore || pagingState === 'loading') return;
    const scope = scopeRef.current;
    setPagingState('loading');
    try {
      const page = sanitizeSharedHistoryPage(await api.peerMessages(peerId, cursor), { attachmentUrl });
      if (scopeRef.current !== scope) return;
      setHistory((previous) => prependSharedPage(previous, page, cursor));
      setPagingState('idle');
    } catch {
      if (scopeRef.current === scope) setPagingState('error');
    }
  });

  const ask = useStableCallback((question) => {
    const text = String(question || '');
    const socket = socketRef.current;
    if (!text.trim() || asking || !allowQuestions || !connected || quota?.exhausted || !socket) return false;
    setNotice(''); setAnswer(''); setAsking(true);
    activeQuestionRef.current = text;
    setActiveQuestion(text);
    socket.send(JSON.stringify({ type: 'ask_start', question: text }));
    return true;
  });

  const stopAsking = useStableCallback(() => {
    socketRef.current?.send(JSON.stringify({ type: 'ask_stop' }));
  });

  const reconnect = useStableCallback(() => reconnectRef.current?.());

  return {
    history, loadState, pagingState, liveText, recentActivity,
    connected, allowQuestions, quota, notice,
    discussion, activeQuestion, answer, asking, restoredQuestion,
    loadEarlier, ask, stopAsking, reconnect,
  };
}
