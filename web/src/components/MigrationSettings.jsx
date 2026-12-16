// 设置 > 个人 > 迁移:从 Claude Code / Codex / OpenCode 一次性搬到 ACECode。
// 页面只有三张来源卡片;点「迁移」打开分步向导:选择 → 确认 → 迁移(会话在后台导入,
// 关掉窗口也继续)→ 完成。分组、默认勾选、确认摘要、进度与结果分组都在 lib/settingsMigration.js。
import { useCallback, useEffect, useId, useRef, useState } from 'react';
import { api } from '../lib/api.js';
import { clsx } from '../lib/format.js';
import {
  groupCheckState,
  groupMigrationItems,
  groupOutcomes,
  initialSelection,
  isSelectable,
  itemDetailText,
  itemStatusText,
  jobProgress,
  MIGRATION_SOURCES,
  MIGRATION_STEPS,
  migrationErrorText,
  reasonText,
  selectedIds,
  selectionSummary,
  sourceCardView,
  toggleGroupSelection,
  toggleItemSelection,
} from '../lib/settingsMigration.js';
import { Modal } from './Modal.jsx';
import { VsIcon } from './Icon.jsx';

const primaryButtonClass = 'px-3 py-1 text-[12px] bg-accent text-white rounded disabled:opacity-60 shrink-0';
const secondaryButtonClass = 'px-3 py-1 text-[12px] rounded border border-border bg-surface hover:bg-surface-hi transition disabled:opacity-50 shrink-0';
const linkButtonClass = 'px-1 py-0.5 text-[11px] text-accent hover:underline disabled:opacity-50';
const iconButtonClass = 'w-7 h-7 inline-flex items-center justify-center rounded text-fg-mute hover:text-fg hover:bg-surface-alt transition';

function Stepper({ current }) {
  return (
    <ol className="mb-5 flex items-center gap-2">
      {MIGRATION_STEPS.map((label, index) => {
        const done = index < current;
        const active = index === current;
        return (
          <li key={label} className={clsx('flex min-w-0 items-center gap-2', index < MIGRATION_STEPS.length - 1 && 'flex-1')}
            aria-current={active ? 'step' : undefined}>
            <span className={clsx('flex h-6 w-6 shrink-0 items-center justify-center rounded-full border text-[12px]',
              active ? 'border-accent bg-accent text-white' : done ? 'border-accent text-accent' : 'border-border text-fg-mute')}>
              {done ? <VsIcon name="check" size={12} /> : index + 1}
            </span>
            <span className={clsx('truncate text-[12px]', active ? 'font-medium text-fg' : 'text-fg-mute')}>{label}</span>
            {index < MIGRATION_STEPS.length - 1 && <span className="h-px min-w-[12px] flex-1 bg-border" />}
          </li>
        );
      })}
    </ol>
  );
}

function Footer({ children }) {
  return <div className="mt-5 flex items-center justify-end gap-2">{children}</div>;
}

function GroupCheckbox({ state, disabled, label, onChange }) {
  const ref = useRef(null);
  useEffect(() => {
    if (ref.current) ref.current.indeterminate = state === 'some';
  }, [state]);
  return (
    <input ref={ref} type="checkbox" checked={state === 'all'} disabled={disabled} aria-label={label}
      onChange={(e) => onChange(e.target.checked)} />
  );
}

function ItemRow({ item, checked, onToggle }) {
  const selectable = isSelectable(item);
  const status = itemStatusText(item);
  const detail = itemDetailText(item);
  return (
    <label data-migration-item={item.id}
      className={clsx('flex items-center gap-2 rounded px-2 py-1.5 text-[12px]',
        selectable ? 'cursor-pointer hover:bg-surface-hi' : 'opacity-60')}>
      <input type="checkbox" disabled={!selectable} checked={checked} onChange={onToggle} />
      <span className="min-w-0 flex-1 truncate" title={item.name}>{item.name}</span>
      {item.secret && <VsIcon name="lock" size={12} alt="含密钥" className="shrink-0 text-fg-mute" />}
      {detail && <span className="min-w-0 max-w-[45%] truncate text-fg-mute" title={detail}>{detail}</span>}
      {status && <span className="shrink-0 text-fg-mute">{status}</span>}
    </label>
  );
}

function SelectStep({ scan, selected, setSelected, showAll, setShowAll }) {
  const groups = groupMigrationItems(scan.items, { showAllSessions: showAll });
  if (!groups.length) {
    return <div className="py-8 text-center text-[12px] text-fg-mute">没有可迁移的内容</div>;
  }
  return (
    <div className="max-h-[52vh] overflow-y-auto pr-1">
      {groups.map((group) => {
        const state = groupCheckState(group, selected);
        const chosen = group.selectable.filter((item) => selected.has(item.id)).length;
        return (
          <section key={group.kind} data-migration-group={group.kind} className="mb-2">
            <div className="flex items-center gap-2 px-2 pb-1 pt-2 text-[12px] font-medium">
              <GroupCheckbox state={state} disabled={!group.items.some(isSelectable)} label={group.label}
                onChange={(on) => setSelected((prev) => toggleGroupSelection(prev, group, on))} />
              <span>{group.label}</span>
              {group.selectable.length > 0 && (
                <span className="font-normal text-fg-mute">{`${chosen} / ${group.selectable.length}`}</span>
              )}
            </div>
            {group.items.map((item) => (
              <ItemRow key={item.id} item={item} checked={selected.has(item.id)}
                onToggle={() => setSelected((prev) => toggleItemSelection(prev, item))} />
            ))}
            {group.kind === 'session' && (group.hidden > 0 || showAll) && (
              <button type="button" className={clsx(linkButtonClass, 'ml-7 mt-1')}
                onClick={() => setShowAll(!showAll)}>
                {showAll ? '只看最近的会话' : `显示全部会话(另有 ${group.hidden} 个)`}
              </button>
            )}
          </section>
        );
      })}
    </div>
  );
}

function ConfirmStep({ summary }) {
  return (
    <div className="space-y-1">
      {summary.map((row) => (
        <div key={row.kind} data-migration-summary={row.kind}
          className="flex items-center gap-3 rounded-md bg-surface-alt px-3 py-2 text-[12px]">
          <span className="w-24 shrink-0 font-medium">{row.label}</span>
          <span className="w-14 shrink-0 text-fg-2">{`${row.count} 项`}</span>
          <span className="min-w-0 flex-1 truncate text-fg-mute" title={row.target}>{row.target}</span>
          {row.secret > 0 && (
            <span className="flex shrink-0 items-center gap-1 text-fg-mute">
              <VsIcon name="lock" size={12} />
              {`${row.secret} 个密钥`}
            </span>
          )}
        </div>
      ))}
    </div>
  );
}

function ProgressStep({ job }) {
  const progress = jobProgress(job);
  return (
    <div className="py-2">
      <div className="mb-2 flex items-center justify-between text-[12px]">
        <span className="min-w-0 flex-1 truncate text-fg-mute" title={progress.current}>{progress.current}</span>
        <span className="ml-3 shrink-0 tabular-nums">{`${progress.done} / ${progress.total}`}</span>
      </div>
      <div className="h-1.5 overflow-hidden rounded-full bg-surface-alt" role="progressbar"
        aria-valuemin={0} aria-valuemax={progress.total} aria-valuenow={progress.done}>
        <div className="h-full rounded-full bg-accent transition-all" style={{ width: `${progress.percent}%` }} />
      </div>
    </div>
  );
}

function OutcomeList({ title, rows }) {
  if (!rows.length) return null;
  return (
    <div className="mt-3">
      <div className="mb-1 text-[12px] font-medium">{`${title} ${rows.length}`}</div>
      {rows.map((row) => (
        <div key={row.id} className="flex items-center gap-2 px-2 py-1 text-[12px]">
          <span className="min-w-0 flex-1 truncate" title={row.name}>{row.name}</span>
          {row.reason && <span className="max-w-[50%] shrink-0 truncate text-fg-mute" title={reasonText(row.reason)}>{reasonText(row.reason)}</span>}
        </div>
      ))}
    </div>
  );
}

function ResultStep({ job }) {
  const groups = groupOutcomes(job?.results || []);
  return (
    <div>
      <div className="flex items-center gap-4 text-[13px]">
        <span className="text-ok">{`已迁移 ${groups.migrated.length}`}</span>
        <span className="text-fg-mute">{`跳过 ${groups.skipped.length}`}</span>
        <span className={groups.failed.length ? 'text-danger' : 'text-fg-mute'}>{`失败 ${groups.failed.length}`}</span>
      </div>
      <div className="max-h-[40vh] overflow-y-auto">
        <OutcomeList title="失败" rows={groups.failed} />
        <OutcomeList title="跳过" rows={groups.skipped} />
      </div>
    </div>
  );
}

function MigrationWizard({ meta, source, onClose, onChanged }) {
  const titleId = useId();
  const runningJob = source?.job?.state === 'running' ? source.job : null;
  const [step, setStep] = useState(runningJob ? 2 : 0);
  const [scan, setScan] = useState(null);
  const [selected, setSelected] = useState(() => new Set());
  const [showAll, setShowAll] = useState(false);
  const [job, setJob] = useState(runningJob);
  const [busy, setBusy] = useState(false);
  const [error, setError] = useState('');

  useEffect(() => {
    if (runningJob) return undefined;
    let cancelled = false;
    api.scanMigrationSource(meta.id, { refresh: true })
      .then((data) => {
        if (cancelled) return;
        setScan(data);
        setSelected(initialSelection(data?.items || []));
      })
      .catch((e) => {
        if (cancelled) return;
        setScan({ items: [] });
        setError(migrationErrorText(e));
      });
    return () => { cancelled = true; };
  }, [meta.id, runningJob]);

  // 会话在后台导入:迁移这一步每隔一会儿取一次进度,完成后进入结果页。
  useEffect(() => {
    if (step !== 2 || !job?.job_id || job.state !== 'running') return undefined;
    const timer = setTimeout(async () => {
      try {
        const next = await api.getMigrationJob(job.job_id);
        setJob(next);
        if (next?.state === 'complete') {
          setStep(3);
          onChanged();
        }
      } catch (e) {
        setError(migrationErrorText(e));
      }
    }, 700);
    return () => clearTimeout(timer);
  }, [step, job, onChanged]);

  const items = scan?.items || [];
  const summary = selectionSummary(items, selected);
  const start = async () => {
    setBusy(true);
    setError('');
    try {
      const next = await api.runMigration(meta.id, selectedIds(items, selected));
      setJob(next);
      setStep(next?.state === 'complete' ? 3 : 2);
      onChanged();
    } catch (e) {
      setError(migrationErrorText(e));
    } finally {
      setBusy(false);
    }
  };

  return (
    <Modal onClose={onClose} width={600} labelledBy={titleId} dismissOnBackdrop={false}>
      <div className="p-5" data-migration-wizard={meta.id}>
        <div className="mb-4 flex items-center gap-3">
          <div id={titleId} className="flex-1 text-[15px] font-semibold">{`从 ${meta.title} 迁移`}</div>
          <button type="button" className={iconButtonClass} aria-label="关闭" onClick={onClose}>
            <VsIcon name="close" size={14} />
          </button>
        </div>
        <Stepper current={step} />
        {step === 0 && (scan === null ? (
          <div className="py-8 text-center text-[12px] text-fg-mute"><span className="ace-spinner mr-2" />正在读取</div>
        ) : (
          <SelectStep scan={scan} selected={selected} setSelected={setSelected} showAll={showAll} setShowAll={setShowAll} />
        ))}
        {step === 1 && <ConfirmStep summary={summary} />}
        {step === 2 && <ProgressStep job={job} />}
        {step === 3 && <ResultStep job={job} />}
        {error && <p className="mt-3 text-[12px] text-danger">{error}</p>}
        <Footer>
          {step === 0 && (
            <>
              <button type="button" className={secondaryButtonClass} onClick={onClose}>取消</button>
              <button type="button" data-ace-dialog-primary="true" className={primaryButtonClass}
                disabled={!summary.length} onClick={() => setStep(1)}>下一步</button>
            </>
          )}
          {step === 1 && (
            <>
              <button type="button" className={secondaryButtonClass} disabled={busy} onClick={() => setStep(0)}>上一步</button>
              <button type="button" data-ace-dialog-primary="true" className={primaryButtonClass}
                disabled={busy || !summary.length} onClick={start}>开始迁移</button>
            </>
          )}
          {step === 2 && (
            <button type="button" className={secondaryButtonClass} onClick={onClose}>在后台继续</button>
          )}
          {step === 3 && (
            <button type="button" data-ace-dialog-primary="true" className={primaryButtonClass} onClick={onClose}>完成</button>
          )}
        </Footer>
      </div>
    </Modal>
  );
}

function SourceCard({ meta, source, onOpen }) {
  const view = sourceCardView(source);
  return (
    <article data-migration-source={meta.id} className="flex min-w-0 flex-col rounded-lg border border-border bg-surface p-4">
      <div className="flex items-center gap-2">
        <div className="min-w-0 flex-1 truncate text-[14px]">{meta.title}</div>
        <button type="button" data-migration-open={meta.id} disabled={view.button.disabled}
          className={clsx(view.running ? secondaryButtonClass : primaryButtonClass, 'h-7 w-20 px-0')}
          onClick={onOpen}>
          {view.button.label}
        </button>
      </div>
      <p className="mt-2 truncate text-[12px] text-fg-mute" title={view.detail}>{view.detail}</p>
    </article>
  );
}

export function MigrationSettings() {
  const [sources, setSources] = useState(null);
  const [error, setError] = useState('');
  const [open, setOpen] = useState('');

  const load = useCallback(async () => {
    try {
      const data = await api.getMigrationSources();
      setSources(Array.isArray(data?.sources) ? data.sources : []);
      setError('');
    } catch (e) {
      setSources([]);
      setError(migrationErrorText(e));
    }
  }, []);

  useEffect(() => { load(); }, [load]);

  // 关着向导时卡片上也要看得到后台迁移的进度。
  const running = (sources || []).some((source) => source.job?.state === 'running');
  useEffect(() => {
    if (!running || open) return undefined;
    const timer = setInterval(load, 2000);
    return () => clearInterval(timer);
  }, [running, open, load]);

  const byId = new Map((sources || []).map((source) => [source.id, source]));
  const openMeta = MIGRATION_SOURCES.find((meta) => meta.id === open);
  return (
    <>
      <h2 className="text-xl font-bold mb-5">迁移</h2>
      {error && <p className="mb-3 text-[12px] text-danger">{error}</p>}
      {sources === null ? (
        <div className="px-3.5 py-8 text-center text-[12px] text-fg-mute"><span className="ace-spinner mr-2" />加载中</div>
      ) : (
        <div data-migration-cards="true" className="grid grid-cols-1 gap-3 min-[1100px]:grid-cols-2">
          {MIGRATION_SOURCES.map((meta) => (
            <SourceCard key={meta.id} meta={meta} source={byId.get(meta.id)} onOpen={() => setOpen(meta.id)} />
          ))}
        </div>
      )}
      {openMeta && (
        <MigrationWizard meta={openMeta} source={byId.get(openMeta.id)}
          onClose={() => { setOpen(''); load(); }} onChanged={load} />
      )}
    </>
  );
}
