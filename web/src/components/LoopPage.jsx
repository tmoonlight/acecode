import { memo, useCallback, useEffect, useMemo, useRef, useState } from 'react';
import { api } from '../lib/api.js';
import {
  LOOP_LIST_BATCH,
  LOOP_TEMPLATES,
  buildLoopPayload,
  formFromLoop,
  formatDate,
  loopRunPresentation,
  loopScheduleLabel,
  loopStatusDot,
  loopSessionCleanupLabel,
  loopFormForTemplate,
  loopModelLabel,
  loopModelOptions,
  mergeLoopList,
  setLoopSessionCleanup,
  validateLoopForm,
  MAX_KEEP_RECENT_SESSIONS,
} from '../lib/loops.js';
import { keepIfStructurallyEqual } from '../lib/structuralState.js';
import { useStableCallback } from '../lib/useStableCallback.js';
import { VsIcon } from './Icon.jsx';
import { Modal } from './Modal.jsx';
import { toast } from './Toast.jsx';

const WEEKDAYS = [
  [1, '一'], [2, '二'], [3, '三'], [4, '四'], [5, '五'], [6, '六'], [0, '日'],
];
const LOOP_POLL_INTERVAL_MS = 2000;
const STATUS_DOT_CLASS = {
  attention: 'bg-danger',
  active: 'bg-accent animate-pulse',
  enabled: 'bg-ok',
  disabled: 'bg-fg-mute',
};

function normalizeList(value, key) {
  if (Array.isArray(value)) return value;
  return Array.isArray(value?.[key]) ? value[key] : [];
}

function Field({ label, hint = '', children }) {
  return (
    <label className="block space-y-1">
      <span className="text-[12px] font-medium text-fg-2">{label}</span>
      {hint && <span className="ml-1 text-[11px] text-fg-mute">{hint}</span>}
      {children}
    </label>
  );
}

function inputClass(extra = '') {
  return `w-full h-8 px-2.5 rounded-md border border-border bg-bg text-[12px] text-fg outline-none focus:border-accent transition ${extra}`;
}

function runToneClass(present) {
  if (present?.tone === 'error') return 'text-danger';
  if (present?.tone === 'warn') return 'text-warn';
  if (present?.tone === 'ok') return 'text-ok';
  return 'text-accent';
}

function AddLoopDialog({ loop = null, template = null, models, defaultModelName, workspaces, onRefreshModels, onClose, onSaved }) {
  const [form, setForm] = useState(() => {
    const modelName = defaultModelName || models[0]?.name || '';
    return loop ? formFromLoop(loop) : loopFormForTemplate(template, modelName);
  });
  const [saving, setSaving] = useState(false);
  const [error, setError] = useState('');
  const update = (key, value) => setForm((prev) => ({ ...prev, [key]: value }));
  const updateCleanup = (key, checked) => setForm((prev) => setLoopSessionCleanup(prev, key, checked));
  const cleanupOn = form.autoArchiveOldSessions === true || form.autoDeleteOldSessions === true;
  const modelOptions = useMemo(() => loopModelOptions(models, form.modelName), [models, form.modelName]);

  useEffect(() => {
    if (!form.modelName && models[0]?.name) update('modelName', models[0].name);
  }, [form.modelName, models]);

  const submit = async () => {
    const invalid = validateLoopForm(form);
    if (invalid) {
      setError(invalid);
      return;
    }
    setSaving(true);
    setError('');
    try {
      const payload = buildLoopPayload(form, workspaces);
      const saved = loop ? await api.updateLoop(loop.id, payload) : await api.createLoop(payload);
      onSaved(saved);
    } catch (e) {
      setError(e?.message || '保存定时任务失败');
    } finally {
      setSaving(false);
    }
  };

  // 走共享 Modal:Esc 关闭、Tab 只在表单内循环、Enter 触发保存;点遮罩不关(表单内容不能
  // 因误触丢失)。Modal 的对话框容器就是滚动容器,sticky 头尾照旧贴在上下沿。
  return (
    <Modal onClose={onClose} width={620} dismissOnBackdrop={false} labelledBy="loop-dialog-title">
      <>
        <div className="sticky top-0 z-10 h-12 px-5 flex items-center justify-between border-b border-border bg-surface">
          <h2 id="loop-dialog-title" className="text-[16px] font-semibold">{loop ? '编辑定时任务' : '添加定时任务'}</h2>
          <button type="button" onClick={onClose} className="w-7 h-7 rounded-md hover:bg-surface-hi flex items-center justify-center" aria-label="关闭">
            <VsIcon name="close" size={14} />
          </button>
        </div>

        <div className="px-5 py-4 space-y-3.5">
          <Field label="名称">
            <input className={inputClass()} value={form.name} onChange={(e) => update('name', e.target.value)} autoFocus />
          </Field>

          <Field label="工作空间" hint="（可选）">
            <div className="flex items-center gap-2">
              <select
                className={inputClass('min-w-0 flex-1')}
                value={form.workspaceHash}
                onChange={(e) => {
                  const workspaceHash = e.target.value;
                  setForm((prev) => ({
                    ...prev,
                    workspaceHash,
                    useWorktree: workspaceHash ? prev.useWorktree : false,
                  }));
                }}
              >
                <option value="">不选择工作空间</option>
                {workspaces.map((workspace) => (
                  <option key={workspace.hash} value={workspace.hash}>{workspace.name || workspace.cwd}</option>
                ))}
              </select>
              <label
                className={`h-8 px-2.5 rounded-md border border-border bg-bg flex items-center gap-1.5 text-[11px] ${
                  form.workspaceHash ? 'text-fg cursor-pointer' : 'text-fg-mute cursor-not-allowed'
                }`}
                title={form.workspaceHash ? '在独立的 Git worktree 中运行此定时任务' : '请先选择工作空间'}
              >
                <input
                  type="checkbox"
                  checked={!!form.workspaceHash && form.useWorktree === true}
                  disabled={!form.workspaceHash}
                  onChange={(e) => update('useWorktree', e.target.checked)}
                  className="h-3.5 w-3.5 accent-accent"
                />
                <span>worktree</span>
              </label>
            </div>
          </Field>

          <Field label="提示词">
            <div className="rounded-lg border border-border bg-bg overflow-hidden focus-within:border-accent transition">
              <textarea
                value={form.prompt}
                onChange={(e) => update('prompt', e.target.value)}
                className="w-full min-h-[118px] p-2.5 resize-y bg-transparent text-[12px] leading-5 text-fg outline-none"
              />
              <div className="min-h-9 px-2.5 py-1.5 flex flex-wrap items-center gap-1.5 border-t border-border bg-surface">
                <select
                  aria-label="权限模式"
                  className="h-7 px-2 rounded-md bg-transparent text-[11px] text-fg border border-transparent hover:border-border outline-none"
                  value={form.permissionMode}
                  onChange={(e) => update('permissionMode', e.target.value)}
                >
                  <option value="default">默认权限</option>
                  <option value="yolo">完全访问权限</option>
                </select>
                <button type="button" title="刷新模型" onClick={onRefreshModels} className="w-7 h-7 rounded-md hover:bg-surface-hi flex items-center justify-center">
                  <VsIcon name="refresh" size={15} />
                </button>
                <select
                  aria-label="模型"
                  className="h-7 min-w-[200px] max-w-full px-2 rounded-md border border-border bg-surface text-[11px] text-fg outline-none"
                  value={form.modelName}
                  onChange={(e) => update('modelName', e.target.value)}
                >
                  {!modelOptions.length && <option value="">暂无可用模型</option>}
                  {modelOptions.map((option) => <option key={option.value} value={option.value}>{option.label}</option>)}
                </select>
              </div>
            </div>
          </Field>

          <div className="flex flex-wrap items-center gap-2.5" role="group" aria-label="执行频率">
            <span className="shrink-0 text-[12px] font-medium text-fg-2">执行频率</span>
            <div className="inline-flex shrink-0 rounded-md border border-border overflow-hidden">
              {[['period', '周期'], ['interval', '按间隔'], ['once', '单次']].map(([value, label]) => (
                <button
                  key={value}
                  type="button"
                  onClick={() => update('scheduleKind', value)}
                  className={`h-7 px-3.5 text-[11px] ${form.scheduleKind === value ? 'bg-surface-hi text-fg font-medium' : 'text-fg-mute hover:text-fg'}`}
                >{label}</button>
              ))}
            </div>
            {form.scheduleKind === 'period' && (
              <>
                <select aria-label="周期" className={inputClass('!w-[88px] shrink-0')} value={form.period} onChange={(e) => update('period', e.target.value)}>
                  <option value="daily">每天</option>
                  <option value="workdays">工作日</option>
                  <option value="weekly">每周</option>
                </select>
                <input type="time" aria-label="执行时间" className={inputClass('!w-[104px] shrink-0')} value={form.time} onChange={(e) => update('time', e.target.value)} />
              </>
            )}
            {form.scheduleKind === 'interval' && (
              <div className="flex shrink-0 items-center gap-2.5">
                <span className="text-[12px] text-fg-mute">每</span>
                <input type="number" min="1" max="10000" aria-label="间隔数值" className={inputClass('!w-[72px]')} value={form.intervalValue} onChange={(e) => update('intervalValue', e.target.value)} />
                <select aria-label="间隔单位" className={inputClass('!w-[72px]')} value={form.intervalUnit} onChange={(e) => update('intervalUnit', e.target.value)}>
                  <option value="minutes">分钟</option><option value="hours">小时</option><option value="days">天</option>
                </select>
              </div>
            )}
            {form.scheduleKind === 'once' && <input type="datetime-local" aria-label="单次执行时间" className={inputClass('!w-[184px] shrink-0')} value={form.onceAt} onChange={(e) => update('onceAt', e.target.value)} />}
            <label className="ml-auto h-8 px-2.5 rounded-md border border-border bg-bg flex shrink-0 items-center gap-1.5 text-[11px] text-fg cursor-pointer">
              <input
                type="checkbox"
                checked={form.catchUpMissed !== false}
                onChange={(e) => update('catchUpMissed', e.target.checked)}
                className="h-3.5 w-3.5 accent-accent"
              />
              <span>错过后补跑</span>
            </label>
          </div>

          {form.scheduleKind === 'period' && form.period === 'weekly' && (
            <div className="flex flex-wrap items-center gap-1.5 sm:pl-[58px]" aria-label="执行星期">
              {WEEKDAYS.map(([day, label]) => {
                const selected = form.weekdays.includes(day);
                return (
                  <button key={day} type="button" onClick={() => update('weekdays', selected ? form.weekdays.filter((item) => item !== day) : [...form.weekdays, day])} className={`w-7 h-7 rounded-md text-[11px] border ${selected ? 'border-accent bg-accent/10 text-accent' : 'border-border text-fg-mute'}`}>{label}</button>
                );
              })}
            </div>
          )}

          <Field label="生效日期区间" hint="（可选，留空表示始终生效）">
            <div className="grid grid-cols-1 sm:grid-cols-2 gap-2">
              <input type="datetime-local" className={inputClass()} value={form.validFrom} onChange={(e) => update('validFrom', e.target.value)} aria-label="开始时间" />
              <input type="datetime-local" className={inputClass()} value={form.validUntil} onChange={(e) => update('validUntil', e.target.value)} aria-label="结束时间" />
            </div>
          </Field>

          <div className="flex flex-wrap items-center gap-2.5" role="group" aria-label="旧通知">
            <span className="shrink-0 text-[12px] font-medium text-fg-2">旧通知</span>
            {[['autoArchiveOldSessions', '自动归档'], ['autoDeleteOldSessions', '自动删除']].map(([key, label]) => (
              <label key={key} className="h-8 px-2.5 rounded-md border border-border bg-bg flex items-center gap-1.5 text-[11px] text-fg cursor-pointer">
                <input
                  type="checkbox"
                  checked={form[key] === true}
                  onChange={(e) => updateCleanup(key, e.target.checked)}
                  className="h-3.5 w-3.5 accent-accent"
                />
                <span>{label}</span>
              </label>
            ))}
            <label className={`flex shrink-0 items-center gap-1.5 text-[12px] ${cleanupOn ? 'text-fg-2' : 'text-fg-mute'}`}>
              <span>保留最近</span>
              <input
                type="number"
                min="1"
                max={MAX_KEEP_RECENT_SESSIONS}
                aria-label="保留会话数"
                disabled={!cleanupOn}
                className={inputClass('!w-[64px] disabled:opacity-50 disabled:cursor-not-allowed')}
                value={form.keepRecentSessions}
                onChange={(e) => update('keepRecentSessions', e.target.value)}
              />
              <span>个会话</span>
            </label>
          </div>

          {error && <div className="rounded-lg border border-danger/30 bg-danger/10 px-3 py-2 text-[12px] text-danger">{error}</div>}
        </div>

        <div className="sticky bottom-0 h-[52px] px-5 flex items-center gap-3 border-t border-border bg-surface">
          {/* 插件入口暂时只是禁用的占位;手机竖屏放不下,直接不显示。 */}
          <div className="mr-auto flex min-w-0 items-center gap-2 max-sm:hidden">
            <span className="shrink-0 text-[11px] font-medium text-fg-2">插件</span>
            <button type="button" disabled title="插件暂不可用" className="h-8 min-w-[112px] px-2.5 rounded-md border border-dashed border-border text-left text-[11px] text-fg-mute disabled:cursor-not-allowed">暂无插件</button>
          </div>
          <div className="flex shrink-0 items-center gap-2 max-sm:ml-auto">
            <button type="button" onClick={onClose} className="h-8 px-4 rounded-md border border-border text-[12px] hover:bg-surface-hi">取消</button>
            <button type="button" data-ace-dialog-primary="true" onClick={submit} disabled={saving} className="h-8 px-5 rounded-md bg-fg text-bg text-[12px] font-medium disabled:opacity-50">{saving ? '保存中…' : loop ? '保存' : '添加定时任务'}</button>
          </div>
        </div>
      </>
    </Modal>
  );
}

function RunList({ runs, onOpenSession }) {
  if (!runs.length) return <div className="py-4 text-[12px] text-fg-mute">暂无运行记录</div>;
  return (
    <div className="mt-3 border-t border-border divide-y divide-border">
      {runs.map((run) => {
        const present = loopRunPresentation(run);
        return (
          <button key={run.id} type="button" disabled={!run.session_id} onClick={() => onOpenSession(run)} className="w-full py-2 flex items-center gap-3 text-left disabled:cursor-default hover:bg-surface-hi">
            <span className={`text-[11px] min-w-[58px] ${runToneClass(present)}`}>{present.label}</span>
            <span className="text-[12px] text-fg-2">{formatDate(run.scheduled_at_ms)}</span>
            <span className="flex-1 truncate text-[11px] text-fg-mute">{present.reason}</span>
            {present.workspaceTouchedSummary && (
              <span
                className="shrink-0 truncate max-w-[260px] text-[11px] text-warn"
                title={present.workspaceTouched.join('\n')}
              >
                {present.workspaceTouchedSummary}
              </span>
            )}
            {run.session_id && <VsIcon name="arrowRight" size={13} />}
          </button>
        );
      })}
    </div>
  );
}

// 一个任务一行。用 memo 包着:任务对象没换、没展开就不重画,别的任务变了与它无关。
const LoopRow = memo(function LoopRow({
  loop, workspaceName, expanded, runs, onRun, onToggleEnabled, onEdit, onRemove, onToggleRuns, onOpenSession,
}) {
  const latestRun = loop.latest_run || null;
  const latestPresent = latestRun ? loopRunPresentation(latestRun) : null;
  const statusDot = loopStatusDot(loop);
  return (
    <article className="rounded-lg border border-border bg-surface px-3.5 py-2.5">
      <div className="flex flex-wrap sm:flex-nowrap items-center gap-2.5">
        <span aria-hidden="true" data-loop-status={statusDot} className={`w-2 h-2 shrink-0 rounded-full ${STATUS_DOT_CLASS[statusDot]}`} />
        <div className="min-w-0 flex-1">
          <h3 className="text-[13px] font-semibold truncate">{loop.name}</h3>
          <p className="mt-0.5 text-[11px] text-fg-mute truncate">
            {[
              loopScheduleLabel(loop.schedule),
              workspaceName || '无工作空间',
              loop.workspace_hash ? (loop.use_worktree ? 'worktree' : '当前工作区') : '',
              loop.permission_mode === 'default' ? '默认权限' : '完全访问权限',
              loopModelLabel(loop.model_name),
              loopSessionCleanupLabel(loop),
            ].filter(Boolean).join(' · ')}
          </p>
          <p className="mt-0.5 text-[11px] text-fg-mute flex flex-wrap items-center gap-x-1" aria-live="polite">
            <span>最近运行：</span>
            {latestPresent ? <span className={runToneClass(latestPresent)}>{latestPresent.label}</span> : <span>—</span>}
            {latestRun && <span>· {formatDate(latestRun.started_at_ms || latestRun.scheduled_at_ms)}</span>}
            <span>· 下次运行：{loop.enabled && loop.next_run_at_ms ? formatDate(loop.next_run_at_ms) : '—'}</span>
          </p>
        </div>
        <div className="flex w-full sm:w-auto shrink-0 items-center justify-end gap-2.5">
          <button type="button" onClick={() => onRun(loop)}
            aria-label={`立即运行：${loop.name}`} title="立即运行"
            className="w-7 h-7 shrink-0 rounded-md hover:bg-surface-hi flex items-center justify-center text-fg-2 focus-visible:outline focus-visible:outline-2 focus-visible:outline-accent">
            <VsIcon name="run" size={14} />
          </button>
          <button type="button" onClick={() => onToggleEnabled(loop)} className="h-7 px-2.5 rounded-md text-[11px] border border-border hover:bg-surface-hi">{loop.enabled ? '停用' : '启用'}</button>
          <button type="button" onClick={() => onEdit(loop)} className="w-7 h-7 rounded-md hover:bg-surface-hi flex items-center justify-center" title="编辑"><VsIcon name="edit" size={14} /></button>
          <button type="button" onClick={() => onRemove(loop)} className="w-7 h-7 rounded-md hover:bg-surface-hi hover:text-danger flex items-center justify-center" title="删除"><VsIcon name="delete" size={14} /></button>
          <button type="button" onClick={() => onToggleRuns(loop.id)} className="w-7 h-7 rounded-md hover:bg-surface-hi flex items-center justify-center" title="运行记录"><VsIcon name={expanded ? 'expandUp' : 'expandDown'} size={14} /></button>
        </div>
      </div>
      {expanded && <RunList runs={runs || []} onOpenSession={(run) => onOpenSession(loop, run)} />}
    </article>
  );
});

export function LoopPage({ onOpenSession, onSmartAdd }) {
  const [loops, setLoops] = useState([]);
  const [total, setTotal] = useState(0);
  const [limit, setLimit] = useState(LOOP_LIST_BATCH);
  const [models, setModels] = useState([]);
  const [defaultModelName, setDefaultModelName] = useState('');
  const [workspaces, setWorkspaces] = useState([]);
  const [runsByLoop, setRunsByLoop] = useState({});
  const [expanded, setExpanded] = useState('');
  const [dialog, setDialog] = useState(null);
  const [deleteConfirm, setDeleteConfirm] = useState(null);
  const [loading, setLoading] = useState(true);
  const [unsupported, setUnsupported] = useState(false);
  const activityRefresh = useRef(Promise.resolve());
  const scrollRef = useRef(null);
  const loadMoreRef = useRef(null);
  // 下一次取列表的参数:要几个、手里那份的内容指纹。放在 ref 里,轮询不必随它们重建。
  const listRequest = useRef({ limit: LOOP_LIST_BATCH, revision: '' });

  // 只取要显示的这几个、不带提示词;内容没变时服务端只回一句,页面不动。
  const readLoops = useCallback(async () => {
    const request = listRequest.current;
    const data = await api.listLoops({ summary: true, limit: request.limit, ifRevision: request.revision });
    if (data?.unchanged === true) return;
    const items = normalizeList(data, 'loops');
    request.revision = data?.revision || '';
    setLoops((prev) => mergeLoopList(prev, items));
    setTotal(Number.isInteger(data?.total) ? data.total : items.length);
  }, []);

  const refreshModels = useCallback(async () => {
    try { setModels(normalizeList(await api.listModels(true), 'models')); }
    catch (e) { toast({ kind: 'err', text: '刷新模型失败：' + (e?.message || '') }); }
  }, []);
  const load = useCallback(async () => {
    setLoading(true);
    // 模型只有打开对话框时才用得到,不让任务列表等它。
    Promise.all([api.listModels(true), api.getDefaultModel().catch(() => ({ name: '' }))])
      .then(([modelData, defaultModel]) => {
        setModels(normalizeList(modelData, 'models'));
        setDefaultModelName(defaultModel?.name || '');
      })
      .catch((e) => toast({ kind: 'err', text: '刷新模型失败：' + (e?.message || '') }));
    try {
      const [workspaceData] = await Promise.all([api.listWorkspaces(), readLoops()]);
      setWorkspaces(normalizeList(workspaceData, 'workspaces'));
      setUnsupported(false);
    } catch (e) {
      if (e?.status === 404 || e?.status === 501 || e?.code === 'LOOP_UNAVAILABLE') setUnsupported(true);
      else toast({ kind: 'err', text: '读取定时任务失败：' + (e?.message || '') });
    } finally { setLoading(false); }
  }, [readLoops]);
  useEffect(() => { load(); }, [load]);

  const refreshActivity = useCallback((historyId, showHistoryError = false) => {
    // Keep polling and post-run reads in order so an older snapshot cannot replace a newer one.
    const refresh = activityRefresh.current.then(async () => {
      try {
        await readLoops();
        setUnsupported(false);
      } catch (e) {
        if (e?.status === 404 || e?.status === 501 || e?.code === 'LOOP_UNAVAILABLE') setUnsupported(true);
      }
      if (!historyId) return;
      try {
        const result = await api.listLoopRuns(historyId, 20);
        setRunsByLoop((prev) => {
          const runs = keepIfStructurallyEqual(prev[historyId], normalizeList(result, 'runs'));
          return runs === prev[historyId] ? prev : { ...prev, [historyId]: runs };
        });
      } catch (e) {
        if (showHistoryError) toast({ kind: 'err', text: '读取运行记录失败：' + (e?.message || '') });
      }
    });
    activityRefresh.current = refresh;
    return refresh;
  }, [readLoops]);

  useEffect(() => {
    let stopped = false;
    let timer = null;
    const tick = async () => {
      if (!stopped && document.visibilityState !== 'hidden') await refreshActivity(expanded);
      if (!stopped) timer = window.setTimeout(tick, LOOP_POLL_INTERVAL_MS);
    };
    const onVisibilityChange = () => {
      if (document.visibilityState === 'visible') refreshActivity(expanded);
    };
    timer = window.setTimeout(tick, LOOP_POLL_INTERVAL_MS);
    document.addEventListener('visibilitychange', onVisibilityChange);
    return () => {
      stopped = true;
      if (timer) window.clearTimeout(timer);
      document.removeEventListener('visibilitychange', onVisibilityChange);
    };
  }, [expanded, refreshActivity]);

  const visibleLoops = useMemo(() => loops.slice(0, limit), [loops, limit]);
  const hasMore = total > visibleLoops.length;
  // 这一批还没取回来时不再往后要,否则列表末尾一直露着,会一口气加到底。
  const batchReady = loops.length >= Math.min(limit, total);
  const showMore = useStableCallback(() => {
    listRequest.current.limit = limit + LOOP_LIST_BATCH;
    setLimit(limit + LOOP_LIST_BATCH);
    refreshActivity('');
  });
  useEffect(() => {
    const sentinel = loadMoreRef.current;
    if (loading || !hasMore || !batchReady || !sentinel) return undefined;
    const observer = new IntersectionObserver((entries) => {
      if (!entries.some((entry) => entry.isIntersecting)) return;
      observer.disconnect();
      showMore();
    }, { root: scrollRef.current, rootMargin: '0px 0px 600px 0px' });
    observer.observe(sentinel);
    return () => observer.disconnect();
  }, [loading, hasMore, batchReady, limit, showMore]);

  const workspaceByHash = useMemo(() => new Map(workspaces.map((item) => [item.hash, item])), [workspaces]);
  const toggleRuns = useStableCallback(async (id) => {
    if (expanded === id) { setExpanded(''); return; }
    setExpanded(id);
    await refreshActivity(id, true);
  });
  const toggleEnabled = useStableCallback(async (loop) => {
    try {
      const updated = await api.setLoopEnabled(loop.id, !loop.enabled);
      setLoops((prev) => prev.map((item) => item.id === loop.id
        ? { ...updated, latest_run: item.latest_run || null }
        : item));
    } catch (e) {
      toast({ kind: 'err', text: `操作失败：${e?.message || ''}` });
    }
  });
  const runNow = useStableCallback(async (loop) => {
    try {
      await api.runLoopNow(loop.id);
    } catch (e) {
      toast({ kind: 'err', text: `立即运行失败：${e?.message || '请重试'}` });
      return;
    }
    setExpanded(loop.id);
    await refreshActivity(loop.id, true);
  });
  // 列表里的任务不带提示词,编辑前先取完整的一份;取不到就不打开,否则一保存提示词就没了。
  const openEditor = useStableCallback(async (loop) => {
    try {
      const full = await api.getLoop(loop.id);
      setDialog((current) => current || { loop: full });
    } catch (e) {
      toast({ kind: 'err', text: '读取定时任务失败：' + (e?.message || '') });
    }
  });
  const openRunSession = useStableCallback((loop, run) => onOpenSession({
    ...run,
    workspace_hash: loop.workspace_hash,
    workspace_cwd: loop.workspace_cwd,
  }));
  const confirmRemove = async () => {
    const loop = deleteConfirm;
    if (!loop) return;
    setDeleteConfirm(null);
    try {
      await api.deleteLoop(loop.id);
      setLoops((prev) => prev.filter((item) => item.id !== loop.id));
    } catch (e) { toast({ kind: 'err', text: '删除失败：' + (e?.message || '') }); }
  };

  if (unsupported) {
    return <div className="flex-1 flex items-center justify-center text-center p-8"><div><VsIcon name="alarm" size={36} className="mx-auto mb-3 text-fg-mute" /><h1 className="text-lg font-semibold">当前后台不支持定时任务</h1><p className="mt-2 text-[13px] text-fg-mute">请升级并重启 ACECode daemon 后再试。</p></div></div>;
  }

  return (
    <div ref={scrollRef} className="flex-1 overflow-y-auto bg-bg">
      <div className="max-w-[1040px] mx-auto px-6 py-6">
        <div className="flex flex-col sm:flex-row items-start justify-between gap-4">
          <div><h1 className="text-[20px] font-semibold tracking-tight">定时任务</h1><p className="mt-0.5 text-[12px] text-fg-mute">管理定时提醒和计划执行的任务，查看最近运行记录。</p></div>
          <div className="flex flex-wrap items-center gap-2 shrink-0">
            <button type="button" onClick={onSmartAdd} className="h-8 px-3 rounded-md border border-border bg-surface hover:bg-surface-hi text-[12px] flex items-center gap-1.5"><VsIcon name="sparkle" size={15} />智能添加定时任务</button>
            <button type="button" onClick={() => setDialog({})} className="h-8 px-3 rounded-md border border-border bg-surface hover:bg-surface-hi text-[12px] flex items-center gap-1.5"><VsIcon name="add" size={13} />手动添加</button>
          </div>
        </div>

        <section className="mt-6">
          <h2 className="text-[13px] font-medium text-fg-2 mb-2.5">从模板入手</h2>
          <div className="grid grid-cols-1 md:grid-cols-2 gap-2">
            {LOOP_TEMPLATES.map((template) => (
              <button key={template.id} type="button" onClick={() => setDialog({ template })} className="min-h-[68px] p-3 rounded-lg border border-border bg-surface hover:bg-surface-hi hover:border-fg-mute transition text-left flex gap-2.5">
                <span className="w-8 h-8 rounded-md bg-accent-bg text-accent flex items-center justify-center shrink-0"><VsIcon name="alarm" size={16} /></span>
                <span><strong className="block text-[13px] font-semibold">{template.name}</strong><span className="block mt-0.5 text-[11px] leading-4 text-fg-mute">{template.description}</span></span>
              </button>
            ))}
          </div>
        </section>

        <section className="mt-7">
          <div className="mb-2.5 flex items-center justify-between gap-3">
            <h2 className="text-[13px] font-medium text-fg-2">我的定时任务</h2>
            <span className="text-[10px] text-fg-mute">自动刷新运行状态</span>
          </div>
          {loading ? <div className="py-6 text-[12px] text-fg-mute">加载中…</div> : !loops.length ? <div className="py-6 rounded-lg border border-dashed border-border text-center text-[12px] text-fg-mute">还没有定时任务，点击“智能添加定时任务”或“手动添加”开始。</div> : (
            <div className="space-y-2">
              {visibleLoops.map((loop) => (
                <LoopRow
                  key={loop.id}
                  loop={loop}
                  workspaceName={workspaceByHash.get(loop.workspace_hash)?.name || ''}
                  expanded={expanded === loop.id}
                  runs={expanded === loop.id ? runsByLoop[loop.id] : undefined}
                  onRun={runNow}
                  onToggleEnabled={toggleEnabled}
                  onEdit={openEditor}
                  onRemove={setDeleteConfirm}
                  onToggleRuns={toggleRuns}
                  onOpenSession={openRunSession}
                />
              ))}
              {hasMore && <div ref={loadMoreRef} aria-hidden="true" className="h-px" />}
            </div>
          )}
        </section>
      </div>

      {deleteConfirm && (
        <Modal onClose={() => setDeleteConfirm(null)} width={440}>
          {({ close }) => (
            <div className="p-4">
              <div className="text-[14px] font-semibold mb-2">删除定时任务</div>
              <div className="text-[12.5px] text-fg-mute leading-relaxed mb-4">
                {`删除定时任务“${deleteConfirm.name}”？运行记录也会一并删除。`}
              </div>
              <div className="flex justify-end gap-2">
                <button
                  type="button"
                  className="px-3 py-1.5 text-[12.5px] rounded-lg border border-border hover:bg-surface-hi"
                  onClick={close}
                >
                  取消
                </button>
                <button
                  type="button"
                  data-ace-dialog-primary="true"
                  className="px-3 py-1.5 text-[12.5px] rounded-lg border border-danger/40 bg-danger-bg text-danger hover:opacity-80"
                  onClick={confirmRemove}
                >
                  删除
                </button>
              </div>
            </div>
          )}
        </Modal>
      )}

      {dialog && (
        <AddLoopDialog
          loop={dialog.loop}
          template={dialog.template}
          models={models}
          defaultModelName={defaultModelName}
          workspaces={workspaces}
          onRefreshModels={refreshModels}
          onClose={() => setDialog(null)}
          onSaved={(saved) => {
            setLoops((prev) => dialog.loop
              ? prev.map((item) => item.id === saved.id ? { ...saved, latest_run: item.latest_run || null } : item)
              : [{ ...saved, latest_run: null }, ...prev]);
            setDialog(null);
          }}
        />
      )}
    </div>
  );
}
