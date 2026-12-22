import { useCallback, useEffect, useMemo, useRef, useState } from 'react';
import {
  buildConversationTurnPreviews,
  conversationTurnIndexCovers,
  conversationTurnsKey,
  firstLoadedHistoryPosition,
  mergeConversationTurnIndex,
  normalizeConversationTurnIndex,
} from './conversationTurnScrubber.js';

// 对话左侧回合圆点的数据:已加载的提问 + 服务端目录里还没加载的提问。
//
// 打开会话只加载最近一页记录,只数已加载的会让长会话的圆点变少(86 轮只有 34 个,
// 一轮很长时整列都不出现),所以更早的那部分从目录补。目录取不到时退回只数已加载的。
export function useConversationTurns({
  sid, api, items, itemsRef, busy, loaded, historyHasMore, loadEarlier,
}) {
  const turnsKey = useMemo(() => conversationTurnsKey(items), [items]);
  const firstPosition = useMemo(() => firstLoadedHistoryPosition(items), [items]);
  const [prepared, setPrepared] = useState({ sid: '', turns: [] });
  const [indexState, setIndexState] = useState({ sid: '', index: null });
  const [indexVersion, setIndexVersion] = useState(0);
  const index = indexState.sid === sid ? indexState.index : null;

  const needsIndex = !!sid && loaded && historyHasMore
    && !conversationTurnIndexCovers(index, firstPosition);
  useEffect(() => {
    if (!needsIndex || typeof api?.getSessionTurns !== 'function') return undefined;
    let cancelled = false;
    Promise.resolve(api.getSessionTurns(sid)).then((data) => {
      const next = normalizeConversationTurnIndex(data);
      if (!cancelled && next) setIndexState({ sid, index: next });
    }).catch(() => {});
    return () => { cancelled = true; };
  }, [api, sid, needsIndex, firstPosition, indexVersion]);

  // 对话先画出来,空闲时再算圆点。
  useEffect(() => {
    if (!sid || !loaded) return undefined;
    let cancelled = false;
    let frame = 0;
    let idle = 0;
    let timer = 0;
    const prepare = () => {
      if (cancelled) return;
      const loadedTurns = buildConversationTurnPreviews(itemsRef.current, { busy });
      setPrepared({
        sid,
        turns: historyHasMore ? mergeConversationTurnIndex(loadedTurns, index, firstPosition) : loadedTurns,
      });
    };

    frame = window.requestAnimationFrame(() => {
      frame = 0;
      if (cancelled) return;
      if (typeof window.requestIdleCallback === 'function') {
        idle = window.requestIdleCallback(prepare, { timeout: 450 });
        return;
      }
      timer = window.setTimeout(prepare, 0);
    });

    return () => {
      cancelled = true;
      if (frame) window.cancelAnimationFrame(frame);
      if (idle && typeof window.cancelIdleCallback === 'function') {
        window.cancelIdleCallback(idle);
      }
      if (timer) window.clearTimeout(timer);
    };
  }, [busy, turnsKey, sid, loaded, historyHasMore, index, firstPosition, itemsRef]);

  const turns = useMemo(() => (prepared.sid === sid ? prepared.turns : []), [prepared, sid]);

  // 把一轮没加载的记录取回来。连点几个圆点时只有最后一次算数。
  const scopeRef = useRef(null);
  scopeRef.current = sid;
  const requestRef = useRef(0);
  const loadTurn = useCallback(async (turn) => {
    const request = ++requestRef.current;
    const current = () => scopeRef.current === sid && requestRef.current === request;
    const result = await loadEarlier({ messagePosition: turn.position }, { detailed: true });
    // 记录文件被整份换过,目录里的位置可能已经对不上。
    if (result?.status === 'reset' && scopeRef.current === sid) {
      setIndexState({ sid: '', index: null });
      setIndexVersion((version) => version + 1);
    }
    return current() && result?.status === 'loaded' ? { current } : null;
  }, [sid, loadEarlier]);
  const cancelTurnLoad = useCallback(() => { requestRef.current += 1; }, []);

  return { turns, loadTurn, cancelTurnLoad };
}
