// SidePanel「变更」tab 的 git 级视图(openspec redesign-sidepanel-git-changes)。
//
// git 仓库会话下整体替换旧的会话级 hunks 聚合(用户拍板"彻底替换"):
//   - 头部:变更 <branch> → <base ▾> · N 个文件已更改 +A -D + 手动刷新
//   - 列表:numstat 文件行(状态徽标 + ±行数);点击 → 在中间预览详情栏开
//     / 聚焦「变更」页签并展开该文件的 diff(GitChangeReview),而不是行内展开。
//     这是复刻会话级变更旧行为(点击进详情栏页签),与 file 预览一致。
//   - 基线 ▾ 只切换比较对象(查看用,绝不 checkout)
// 性能(design D1/D5):列表一条 numstat;diff 正文由详情栏点谁拉谁;结果按
// (cwd,base) 缓存在共享的 changesCache(与详情栏 GitChangeReview 复用同一份),
// 失效 = 回合结束 / checkout 成功事件 / 手动刷新 / 基线切换;面板隐藏时只标脏
// 不请求。纯状态逻辑在 lib/gitChanges.js(Node 单测),这里做编排与渲染。

import { useCallback, useEffect, useMemo, useRef, useState } from 'react';
import { DEFAULT_CHANGE_LIST_VIEW } from '../lib/changeFileTree.js';
import {
  buildBaseCandidates,
  buildChangeRow,
  buildSummaryLabel,
} from '../lib/gitChanges.js';
import { sessionChangesCache } from '../lib/gitChangesCache.js';
import { useWorkbenchState } from '../lib/useWorkbenchState.js';
import { GIT_STATE_CHANGED_EVENT } from '../lib/gitSessionPill.js';
import { clsx } from '../lib/format.js';
import { AnchoredMenu } from './AnchoredMenu.jsx';
import { ChangeFileList } from './ChangeFileList.jsx';
import { VsIcon } from './Icon.jsx';

export function GitChangesPanel({
  owner,
  api,
  cwd,
  gitInfo,
  busy = false,
  visible = true,
  viewMode = DEFAULT_CHANGE_LIST_VIEW,
  selectedFile = '',
  onOpenFile,
  onOpenFilePreview,
  onBaseChange,
}) {
  const { candidates, initial } = useMemo(
    () => buildBaseCandidates(gitInfo),
    [gitInfo],
  );
  const changesCache = useMemo(() => sessionChangesCache(owner), [owner]);
  const [base, setBase] = useWorkbenchState(owner, `gitBase:${cwd}`, initial);
  const [baseOpen, setBaseOpen] = useState(false);
  const baseAnchorRef = useRef(null);
  const [list, setList] = useState(null);
  const [loading, setLoading] = useState(false);
  const [error, setError] = useState('');      // 'timeout' | 其它文案
  const cwdRef = useRef(cwd);
  cwdRef.current = cwd;
  const baseRef = useRef(base);
  baseRef.current = base;
  const listRef = useRef(list);
  listRef.current = list;
  const visibleRef = useRef(visible);
  visibleRef.current = visible;

  const fetchList = useCallback((force = false) => {
    const targetCwd = cwdRef.current;
    const targetBase = baseRef.current;
    if (!targetCwd || !targetBase) return;
    if (!force) {
      const cached = changesCache.getList(targetCwd, targetBase);
      if (cached) { setList(cached); setError(''); return; }
    }
    // 重拉期间先展示同 (cwd,base) 的 stale 旧数据,避免闪空白;该键从未
    // 成功拉过则清空 —— 否则基线切换失败时,上一个基线的列表/汇总行会和
    // 新基线的错误文案混排(「6 个文件已更改」+「加载失败」同屏)。
    const staleData = changesCache.getListEvenIfStale(targetCwd, targetBase);
    setList(staleData || null);
    setLoading(true);
    api.gitChanges(targetCwd, targetBase)
      .then((data) => {
        if (cwdRef.current !== targetCwd || baseRef.current !== targetBase) return;
        changesCache.putList(targetCwd, targetBase, data);
        setList(data);
        setError('');
      })
      .catch((e) => {
        if (cwdRef.current !== targetCwd || baseRef.current !== targetBase) return;
        setError(e?.status === 504 ? 'timeout' : (e?.body?.error || e?.message || 'error'));
      })
      .finally(() => setLoading(false));
  }, [api, changesCache]);

  // 可见 + (基线 / cwd 变化) → 拉取(缓存命中则零请求)。
  useEffect(() => {
    if (!visible || !cwd || !gitInfo?.is_repo) return;
    fetchList(false);
  }, [visible, cwd, base, gitInfo?.is_repo, fetchList]);

  // 回合结束(busy true→false)→ 标脏;可见则立即重拉。
  const prevBusyRef = useRef(busy);
  useEffect(() => {
    const was = prevBusyRef.current;
    prevBusyRef.current = busy;
    if (!was || busy) return;
    if (!cwdRef.current) return;
    changesCache.markStale(cwdRef.current);
    if (visibleRef.current) fetchList(true);
  }, [busy, fetchList]);

  // checkout 成功(GitSessionPill 广播)→ 同上。
  useEffect(() => {
    const handler = (event) => {
      const changedCwd = event?.detail?.cwd || '';
      if (changedCwd && changedCwd !== cwdRef.current) return;
      changesCache.markStale(cwdRef.current);
      if (visibleRef.current) fetchList(true);
    };
    window.addEventListener(GIT_STATE_CHANGED_EVENT, handler);
    return () => window.removeEventListener(GIT_STATE_CHANGED_EVENT, handler);
  }, [fetchList]);

  // 点击文件行 → 在中间详情栏打开/聚焦「变更」页签并展开该文件的 diff。
  // 一并带当前基线与文件总数,让页签标签显示「变更(N 文件)」。
  const openFile = useCallback((path) => {
    const l = listRef.current;
    const fileCount = l?.total_count ?? (l?.files?.length ?? 0);
    onOpenFile?.(path, baseRef.current, fileCount);
  }, [onOpenFile]);

  const selectBase = useCallback((next) => {
    setBaseOpen(false);
    setBase(next);
    onBaseChange?.(next);
  }, [onBaseChange]);

  if (!gitInfo?.is_repo) return null;

  const rows = useMemo(() => (list?.files || []).map(buildChangeRow), [list]);
  const summaryLabel = buildSummaryLabel(list);

  return (
    <div className="ace-change-compact-panel" data-change-region="side-panel-git">
      <div className="ace-change-compact-summary" data-desktop-review-kind="summary">
        <div className="ace-review-title min-w-0">
          <VsIcon name="diff" size={15} className="shrink-0" />
          <span className="shrink-0">变更</span>
          <span className="text-fg-mute font-normal min-w-0 basis-[72px] truncate max-w-[72px]" title={list?.branch || gitInfo.branch}>
            {list?.branch || gitInfo.branch}
          </span>
          <VsIcon name="arrowRight" size={12} className="text-fg-mute opacity-60 shrink-0" />
          <div className="flex min-w-12">
            <button
              ref={baseAnchorRef}
              type="button"
              className="inline-flex items-center gap-0.5 text-fg-mute hover:text-fg transition-colors min-w-0 max-w-full"
              aria-haspopup="menu"
              aria-expanded={baseOpen}
              onClick={() => setBaseOpen(!baseOpen)}
              title={`比较基线:${base}(仅切换查看对象,不会 checkout)`}
            >
              <span className="truncate max-w-[110px]">{base}</span>
              <VsIcon name="expandDown" size={11} className="opacity-60 shrink-0" />
            </button>
            {baseOpen && (
              <AnchoredMenu
                anchorRef={baseAnchorRef}
                onClose={() => setBaseOpen(false)}
                width={320}
                maxHeightRatio={0.6}
                role="menu"
                aria-label={base}
                className="bg-surface border border-border ace-shadow rounded-lg z-50 py-1"
              >
                {candidates.map((c) => (
                  <button
                    key={c}
                    type="button"
                    role="menuitemradio"
                    aria-checked={c === base}
                    className={clsx(
                      'w-full text-left px-2.5 py-1 text-[12px] whitespace-normal [overflow-wrap:anywhere] transition-colors',
                      c === base ? 'bg-accent/10 text-accent font-medium' : 'text-fg hover:bg-surface-hi',
                    )}
                    onClick={() => selectBase(c)}
                  >
                    {c}
                  </button>
                ))}
              </AnchoredMenu>
            )}
          </div>
        </div>
        <div className="flex items-center gap-1.5 shrink-0">
          {loading && <span className="ace-spinner w-3 h-3" />}
          <button
            type="button"
            className="ace-side-panel-refresh-btn !static"
            title="刷新变更列表"
            aria-label="刷新变更列表"
            onClick={() => { changesCache.markStale(cwdRef.current); fetchList(true); }}
          >
            <VsIcon name="refresh" size={14} />
          </button>
        </div>
      </div>

      {list && (
        <div className="px-2.5 py-1 text-[11px] text-fg-mute flex items-center gap-2 border-b border-border/50">
          <span className="truncate">{summaryLabel}</span>
          <span className="ml-auto shrink-0">
            <span className="ace-change-add">+{list.total_additions ?? 0}</span>{' '}
            <span className="ace-change-del">-{list.total_deletions ?? 0}</span>
          </span>
        </div>
      )}

      {(error || !list || rows.length === 0) ? (
        <div className="ace-change-compact-list">
        {error === 'timeout' && (
          <div className="ace-empty-state">
            <div>git 响应超时(仓库可能很大)</div>
            <button
              type="button"
              className="mt-1 px-2 py-1 text-[11px] rounded border border-border hover:bg-surface-hi transition-colors"
              onClick={() => fetchList(true)}
            >
              重试
            </button>
          </div>
        )}
        {error && error !== 'timeout' && (
          <div className="ace-empty-state text-danger">加载失败:{error}</div>
        )}
        {!error && list && rows.length === 0 && (
          <div className="ace-empty-state">工作区相对 {base} 无变更</div>
        )}
        </div>
      ) : (
        <ChangeFileList
          owner={owner}
          viewKey={`git:${base}`}
          rows={rows}
          viewMode={viewMode}
          cwd={cwd}
          selectedFile={selectedFile}
          showStatus
          onOpenFile={openFile}
          onOpenFilePreview={onOpenFilePreview}
          guardDeletedPreview
        />
      )}
    </div>
  );
}
