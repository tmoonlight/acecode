// 共享会话页:别人分享给我的会话,在主区域里按普通会话的样子显示。
//
// 记录走主会话同一套投影与渲染(TranscriptItems),所以消息、工具卡片、「已处理」折叠、
// 完成总结都与本机会话同构;区别只在能力:
//   - 内容来自对端,整棵子树挂 ExternalContentContext:不执行对方的可视化代码,
//     不替对方的地址请求图片;文件链接、分叉、子代理记录这些要本机会话才有的入口关掉。
//   - 没有发给对方主会话的输入框、审批与中止。可交互的链接底部是「向此会话提问」,
//     问答独立于对方的会话记录;只读链接底部只有一行状态。
// 顶栏那排会话按钮由 ChatView 按辅助页处理(留在原位、全部禁用)。

import { useEffect, useLayoutEffect, useMemo, useRef, useState } from 'react';
import {
  CHAT_TAIL_FOLLOW_STATE,
  chatScrollMetrics,
  isChatNearTail,
  nextChatTailFollowState,
  observeChatTailContent,
  shouldAutoFollowChatTail,
} from '../lib/chatScrollFollow.js';
import { sharedSessionRunning, sharedTranscriptItems, withSharedLiveText } from '../lib/sharedSessionState.js';
import { READ_ONLY_TRANSCRIPT_CAPABILITIES } from '../lib/transcriptItemPresentation.js';
import { projectCollapsedTranscriptItems } from '../lib/transcriptProjection.js';
import { SHARED_SESSION_NOTICE, useSharedSessionTranscript } from '../lib/useSharedSessionTranscript.js';
import { useStableCallback } from '../lib/useStableCallback.js';
import { ExternalContentContext } from './ExternalContentContext.jsx';
import { VsIcon } from './Icon.jsx';
import { GuestDiscussion, GuestQuestionComposer } from './SharedSessionQuestions.jsx';
import { SessionImageGallery } from './ImageGallery.jsx';
import { TranscriptItems } from './TranscriptItems.jsx';

function noticeText(notice) {
  if (notice === SHARED_SESSION_NOTICE.LOAD_FAILED) return '无法读取共享会话，请确认连接或向对方索取新链接';
  if (notice === SHARED_SESSION_NOTICE.DISCONNECTED) return '连接已断开，请确认分享仍然有效';
  if (notice === SHARED_SESSION_NOTICE.INVALID) return '此分享已失效，请向对方索取新链接';
  if (notice === SHARED_SESSION_NOTICE.ASK_FAILED) return '提问失败，请重试';
  if (notice === SHARED_SESSION_NOTICE.READ_ONLY) return '此链接仅允许查看';
  return '';
}

function quotaText(quota) {
  if (!quota?.exhausted) return '';
  return quota.resetsAtMs
    ? `提问额度已用完，将于 ${new Date(quota.resetsAtMs).toLocaleString()} 恢复`
    : '今日提问额度已用完';
}

export function RemoteSessionView({ api, peer, messageAutoCollapse = true }) {
  const session = useSharedSessionTranscript({ api, peer });
  const {
    history, loadState, pagingState, liveText, recentActivity,
    connected, allowQuestions, quota, notice,
    discussion, activeQuestion, answer, asking, restoredQuestion,
  } = session;
  const running = sharedSessionRunning(history, { liveText, recentActivity });
  // 历史行只随记录变化重算;正在输出的正文另拼一行,每来一段不重过整份记录。
  const historyItems = useMemo(() => sharedTranscriptItems(history), [history]);
  const rawItems = useMemo(() => withSharedLiveText(historyItems, liveText), [historyItems, liveText]);
  const items = useMemo(
    () => projectCollapsedTranscriptItems(rawItems, {
      messageAutoCollapse,
      deferTrailingToolSummary: running,
      ensureLiveActivity: running,
      liveTurnId: `shared:${peer.id}`,
    }),
    [messageAutoCollapse, peer.id, rawItems, running],
  );

  const [expandedActivityKeys, setExpandedActivityKeys] = useState(() => new Set());
  const [collapsedMediaKeys, setCollapsedMediaKeys] = useState(() => new Set());
  const scrollRef = useRef(null);
  const contentRef = useRef(null);
  const tailFollowStateRef = useRef(CHAT_TAIL_FOLLOW_STATE.FOLLOWING);
  const scrollActivityRef = useRef({ prev: null, pointerActive: false });
  const prependAnchorRef = useRef(null);
  const [awayFromTail, setAwayFromTail] = useState(false);

  const followTail = useStableCallback(() => {
    if (!shouldAutoFollowChatTail(tailFollowStateRef.current)) return;
    const el = scrollRef.current;
    if (el) el.scrollTop = el.scrollHeight;
  });
  const pauseTailFollow = useStableCallback(() => {
    tailFollowStateRef.current = nextChatTailFollowState(tailFollowStateRef.current, { type: 'review_pause' });
  });
  // 展开过折叠或往上翻之后不再自动跟随;对方有新进展时靠这个按钮回到底部。
  const jumpToTail = useStableCallback(() => {
    tailFollowStateRef.current = nextChatTailFollowState(tailFollowStateRef.current, { type: 'session_reset' });
    const el = scrollRef.current;
    if (el) el.scrollTop = el.scrollHeight;
    setAwayFromTail(false);
  });
  const syncAwayFromTail = useStableCallback(() => {
    const el = scrollRef.current;
    const away = !!el && !isChatNearTail(chatScrollMetrics(el));
    setAwayFromTail((current) => (current === away ? current : away));
  });
  const toggleKey = (setter) => (key) => {
    pauseTailFollow();
    setter((previous) => {
      const next = new Set(previous);
      if (next.has(key)) next.delete(key);
      else next.add(key);
      return next;
    });
  };
  const toggleActivity = useStableCallback(toggleKey(setExpandedActivityKeys));
  const toggleMedia = useStableCallback(toggleKey(setCollapsedMediaKeys));

  useLayoutEffect(() => {
    tailFollowStateRef.current = nextChatTailFollowState(tailFollowStateRef.current, { type: 'session_reset' });
    scrollActivityRef.current = { prev: null, pointerActive: false };
    setExpandedActivityKeys(new Set());
    setCollapsedMediaKeys(new Set());
    setAwayFromTail(false);
  }, [peer.id]);

  // 往前翻出更早的消息后,保持原来看着的那一行不动;其余更新按「在底部就跟随」处理。
  useLayoutEffect(() => {
    const el = scrollRef.current;
    const anchor = prependAnchorRef.current;
    if (el && anchor && pagingState !== 'loading') {
      prependAnchorRef.current = null;
      el.scrollTop = anchor.top + (el.scrollHeight - anchor.height);
      return;
    }
    followTail();
    syncAwayFromTail();
  }, [followTail, syncAwayFromTail, items, discussion, activeQuestion, answer, pagingState]);

  useEffect(() => observeChatTailContent(contentRef.current, () => {
    followTail();
    syncAwayFromTail();
  }), [followTail, syncAwayFromTail, peer.id]);

  useEffect(() => {
    const clearPointerActive = () => { scrollActivityRef.current.pointerActive = false; };
    window.addEventListener('pointerup', clearPointerActive);
    window.addEventListener('pointercancel', clearPointerActive);
    return () => {
      window.removeEventListener('pointerup', clearPointerActive);
      window.removeEventListener('pointercancel', clearPointerActive);
    };
  }, []);

  const loadEarlier = () => {
    const el = scrollRef.current;
    if (el) prependAnchorRef.current = { top: el.scrollTop, height: el.scrollHeight };
    pauseTailFollow();
    return session.loadEarlier();
  };

  const alert = quotaText(quota) || noticeText(notice);
  const canReconnect = !connected && notice === SHARED_SESSION_NOTICE.DISCONNECTED;

  return (
    <ExternalContentContext.Provider value>
      <div
        className="ace-session-panel flex-1 flex flex-col min-w-0 min-h-0 relative bg-surface"
        data-remote-session-view="true"
        data-session-content-loading-anchor="true"
      >
        <div className="relative flex-1 min-h-0 pr-1.5">
          <SessionImageGallery
            sessionId={`shared:${peer.id}`}
            items={historyItems}
            hasEarlier={history.hasMore === true}
            loadEarlier={loadEarlier}
          >
          <div
            ref={scrollRef}
            onScroll={() => {
              const el = scrollRef.current;
              if (!el) return;
              const metrics = chatScrollMetrics(el);
              tailFollowStateRef.current = nextChatTailFollowState(tailFollowStateRef.current, {
                type: 'scroll',
                metrics,
                prevMetrics: scrollActivityRef.current.prev,
                userGesture: scrollActivityRef.current.pointerActive,
              });
              scrollActivityRef.current.prev = metrics;
              syncAwayFromTail();
            }}
            onWheel={(event) => { if (event.deltaY < 0) pauseTailFollow(); }}
            onPointerDown={() => { scrollActivityRef.current.pointerActive = true; }}
            className="ace-chat-transcript-scroll h-full overflow-y-auto pl-[35px] pr-3.5 py-3"
          >
            <div ref={contentRef} className="flex flex-col gap-3">
              {history.hasMore && (
                <div className="flex min-h-10 items-center justify-center gap-3 py-1.5 text-[12px] text-fg-mute" aria-busy={pagingState === 'loading'}>
                  {pagingState === 'loading' ? (
                    <span role="status" className="inline-flex items-center gap-2 py-1">
                      <span className="ace-spinner motion-reduce:animate-none" aria-hidden="true" />
                      正在加载更早的消息…
                    </span>
                  ) : (
                    <>
                      {pagingState === 'error' && <span role="status">更早的消息加载失败</span>}
                      <button
                        type="button"
                        onClick={loadEarlier}
                        className="px-3 py-1 rounded-full border border-border bg-surface hover:bg-surface-hi hover:text-fg transition focus-visible:outline-none focus-visible:ring-2 focus-visible:ring-accent/25"
                      >
                        {pagingState === 'error' ? '重试' : '显示更早的消息'}
                      </button>
                    </>
                  )}
                </div>
              )}
              {loadState === 'loading' && (
                <div role="status" className="flex items-center gap-2 px-1 py-2 text-[12px] text-fg-mute">
                  <span className="ace-spinner" aria-hidden="true" /> 加载会话记录…
                </div>
              )}
              <TranscriptItems
                items={items}
                messageAutoCollapse={messageAutoCollapse}
                capabilities={READ_ONLY_TRANSCRIPT_CAPABILITIES}
                expandedActivityKeys={expandedActivityKeys}
                collapsedMediaKeys={collapsedMediaKeys}
                onToggleActivity={toggleActivity}
                onToggleMedia={toggleMedia}
                sessionRunning={running}
                onReviewToggle={pauseTailFollow}
              />
              {loadState === 'loaded' && items.length === 0 && (
                <div className="px-1 py-2 text-[12px] text-fg-mute">暂无会话内容</div>
              )}
              <GuestDiscussion discussion={discussion} activeQuestion={activeQuestion} answer={answer} asking={asking} />
            </div>
          </div>
          </SessionImageGallery>
          {awayFromTail && (
            <button
              type="button"
              onClick={jumpToTail}
              className="ace-chat-tail-button absolute bottom-3 left-1/2 -translate-x-1/2 z-20 flex h-9 w-9 items-center justify-center rounded-full border border-border bg-surface text-fg ace-shadow-lg hover:bg-surface-hi focus-visible:outline focus-visible:outline-2 focus-visible:outline-offset-2 focus-visible:outline-accent"
              title={running ? '运行中' : '滚动到底部'}
              aria-label="滚动到底部"
            >
              {running ? (
                <>
                  <span className="ace-chat-tail-progress" aria-hidden="true"><span /><span /><span /></span>
                  <VsIcon name="ArrowDown" size={18} className="ace-chat-tail-hover-arrow" />
                </>
              ) : <VsIcon name="ArrowDown" size={18} />}
            </button>
          )}
        </div>
        {alert && (
          <div role="alert" className="flex shrink-0 items-center gap-3 px-4 pt-2 text-[12px] text-danger">
            <span className="min-w-0">{alert}</span>
            {canReconnect && (
              <button type="button" className="shrink-0 text-accent hover:underline" onClick={session.reconnect}>
                重新连接
              </button>
            )}
          </div>
        )}
        {allowQuestions ? (
          <div className="ace-composer-dock pt-2">
            <GuestQuestionComposer
              disabled={!connected || !!quota?.exhausted}
              asking={asking}
              restored={restoredQuestion}
              onAsk={session.ask}
              onStop={session.stopAsking}
            />
          </div>
        ) : (
          <div
            role="status"
            className="min-h-11 shrink-0 border-t border-border bg-surface px-4 py-2.5 text-[12px] leading-5 text-fg-mute"
            data-shared-session-read-only="true"
          >
            此链接仅允许查看
          </div>
        )}
      </div>
    </ExternalContentContext.Provider>
  );
}
