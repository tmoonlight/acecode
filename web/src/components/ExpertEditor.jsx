import { useCallback, useEffect, useMemo, useState } from 'react';
import { api } from '../lib/api.js';
import {
  CAPABILITY_KINDS,
  EXPERT_AVATAR_STATES,
  EXPERT_SAMPLING_INPUTS,
  capabilityOptionsWithSaved,
  collectExpertTags,
  expertEditorErrorTab,
  expertPayloadFromForm,
  filterExperts,
  groupBuiltinToolOptions,
  normalizeCapabilityCatalog,
  normalizeStringList,
  selectedTeamMemberRows,
  setCapabilitySelectionBatch,
  setCapabilityScopeMode,
  singleExpertsForTeam,
  toggleCapabilitySelection,
  toggleTeamExpert,
  validateExpertFormFields,
} from '../lib/expertComponents.js';
import { clsx } from '../lib/format.js';
import { Modal, Toggle } from './Modal.jsx';
import { ExpertAvatar } from './ExpertCatalog.jsx';
import { VsIcon } from './Icon.jsx';

const inputClass = 'h-8 w-full rounded-md border border-border bg-surface-alt px-2.5 text-[12px] text-fg outline-none transition placeholder:text-fg-mute focus:border-accent';
const textareaClass = 'w-full resize-y rounded-md border border-border bg-surface-alt px-2.5 py-2 text-[12px] leading-5 text-fg outline-none transition placeholder:text-fg-mute focus:border-accent';

function Field({ label, hint = '', error = '', required = false, children, className = '' }) {
  return (
    <label className={clsx('block min-w-0', className)}>
      <span className="flex items-center gap-1 text-[12px] font-medium text-fg-2">
        {label}
        {required && <span className="text-danger" aria-hidden="true">*</span>}
      </span>
      {hint && <span className="mt-0.5 block text-[10px] text-fg-mute">{hint}</span>}
      <span className="mt-1.5 block">{children}</span>
      {error && <span className="mt-1 block text-[10px] text-danger">{error}</span>}
    </label>
  );
}

function TagEditor({ value, suggestions, onChange }) {
  const [draft, setDraft] = useState('');
  const tags = normalizeStringList(value);
  const add = (raw) => {
    const additions = normalizeStringList(String(raw || '').split(/[,，\n]/));
    if (additions.length === 0) return;
    onChange(normalizeStringList([...tags, ...additions]));
    setDraft('');
  };
  const available = suggestions.filter((tag) => !tags.includes(tag)).slice(0, 8);

  return (
    <div className="rounded-md border border-border bg-surface-alt p-2 focus-within:border-accent">
      <div className="flex min-h-6 flex-wrap gap-1.5">
        {tags.map((tag) => (
          <span key={tag} className="inline-flex h-6 items-center gap-1 rounded bg-accent-bg px-2 text-[11px] text-accent">
            <span>{tag}</span>
            <button
              type="button"
              onClick={() => onChange(tags.filter((item) => item !== tag))}
              className="text-fg-mute hover:text-accent"
              aria-label={`移除 Tag ${tag}`}
            >
              <VsIcon name="close" size={10} />
            </button>
          </span>
        ))}
        <input
          value={draft}
          onChange={(event) => setDraft(event.target.value)}
          onBlur={() => add(draft)}
          onKeyDown={(event) => {
            if (event.key === 'Enter' || event.key === ',') {
              event.preventDefault();
              add(draft);
            }
            if (event.key === 'Backspace' && !draft && tags.length > 0) {
              onChange(tags.slice(0, -1));
            }
          }}
          className="h-6 min-w-[110px] flex-1 bg-transparent px-1 text-[12px] text-fg outline-none placeholder:text-fg-mute"
          placeholder={tags.length > 0 ? '继续添加 Tag' : '输入后按 Enter 添加'}
        />
      </div>
      {available.length > 0 && (
        <div className="mt-2 flex flex-wrap gap-1 border-t border-border pt-2">
          {available.map((tag) => (
            <button
              key={tag}
              type="button"
              onClick={() => onChange([...tags, tag])}
              className="h-5 rounded px-1.5 text-[10px] text-fg-mute hover:bg-surface-hi hover:text-fg"
            >
              <VsIcon name="add" size={10} /> {tag}
            </button>
          ))}
        </div>
      )}
    </div>
  );
}

function BasicEditor({ form, errors, tagSuggestions, update }) {
  const isTeam = form.type === 'team';
  const stateAvatars = form.stateAvatars || {};
  const stateAvatarUrls = form.stateAvatarUrls || {};
  const updateStateAvatar = (state, value) => {
    update('stateAvatars', { ...stateAvatars, [state]: value });
  };
  return (
    <div data-expert-editor-basic="true" className="grid grid-cols-1 gap-4 lg:grid-cols-2">
      <Field label={isTeam ? '专家团名称' : '专家名称'} error={errors.displayName} required>
        <input
          autoFocus
          className={inputClass}
          value={form.displayName}
          onChange={(event) => update('displayName', event.target.value)}
          placeholder={isTeam ? '产品交付专家团' : '高级开发工程师'}
        />
      </Field>
      <Field label="职业 / 定位">
        <input
          className={inputClass}
          value={form.profession}
          onChange={(event) => update('profession', event.target.value)}
          placeholder={isTeam ? '研发交付' : '资深开发工程师'}
        />
      </Field>
      <Field label="Tag" hint="Tag 可多选；同一专家会出现在每个已选 Tag 下">
        <TagEditor value={form.tags} suggestions={tagSuggestions} onChange={(value) => update('tags', value)} />
      </Field>
      <Field label="能力介绍" hint="简要说明什么时候适合派遣这个组件" className="lg:col-span-2">
        <textarea
          className={clsx(textareaClass, 'min-h-[76px]')}
          value={form.description}
          onChange={(event) => update('description', event.target.value)}
          placeholder="用一段话介绍能够解决的问题和交付方式"
        />
      </Field>
      <Field label="擅长领域" hint="一行一个；显示在卡片与详情中">
        <textarea
          className={clsx(textareaClass, 'min-h-[112px]')}
          value={form.expertiseText}
          onChange={(event) => update('expertiseText', event.target.value)}
          placeholder={'系统架构\n代码质量\n高并发'}
        />
      </Field>
      <Field label="开场白" hint="一行一个；只在详情中显示，可填入真实聊天框">
        <textarea
          className={clsx(textareaClass, 'min-h-[112px]')}
          value={form.quickPromptsText}
          onChange={(event) => update('quickPromptsText', event.target.value)}
          placeholder={'审查当前改动\n帮我设计这项功能'}
        />
      </Field>
      {!isTeam && (
        <Field
          label="工作方式 / 系统提示"
          hint="描述思考方法、工作步骤和交付格式"
          error={errors.instructions}
          required
          className="lg:col-span-2"
        >
          <textarea
            className={clsx(textareaClass, 'min-h-[148px]')}
            value={form.instructions}
            onChange={(event) => update('instructions', event.target.value)}
            placeholder="先理解目标和现有实现，再给出可验证的方案；说明关键取舍与风险。"
          />
        </Field>
      )}
      <fieldset data-expert-sampling="true" className="min-w-0 border-t border-border pt-4 lg:col-span-2">
        <legend className="px-1 text-[14px] font-semibold text-fg">采样参数（可选）</legend>
        <p className="mb-3 text-[12px] leading-5 text-fg-mute">
          {isTeam
            ? '作为团队默认值；成员自己的采样设置优先，留空的参数继承模型设置。'
            : '留空的参数继承模型设置；发起子任务时可单独覆盖。'}
          参数需受所用模型支持。
        </p>
        <div className="grid grid-cols-2 gap-3 lg:grid-cols-4">
          {EXPERT_SAMPLING_INPUTS.map(({ field, label, range, ...constraints }) => (
            <label key={field} className="block min-w-0 text-[12px] font-normal text-fg-2">
              <span>{label}</span>
              <input
                type="number"
                {...constraints}
                value={form.sampling?.[field] ?? ''}
                onChange={(event) => update('sampling', { ...form.sampling, [field]: event.target.value })}
                placeholder="继承模型"
                aria-invalid={!!errors.sampling?.[field]}
                aria-describedby={`expert-sampling-${field}-hint`}
                className={clsx(inputClass, 'mt-1.5')}
              />
              <span id={`expert-sampling-${field}-hint`} className={clsx('mt-1 block text-[11px]', errors.sampling?.[field] ? 'text-danger' : 'text-fg-mute')}>
                {errors.sampling?.[field] || range}
              </span>
            </label>
          ))}
        </div>
      </fieldset>
      <section
        data-expert-state-avatars="true"
        className="rounded-lg border border-border bg-surface p-3.5 lg:col-span-2"
      >
        <div className="text-[13px] font-semibold text-fg">状态头像（可选）</div>
        <p className="mt-1 text-[11px] leading-5 text-fg-mute">
          填写专家包内已经存在的图片相对路径；这里不会上传、生成或转换文件。未配置的状态会使用主头像，GIF 会保留原始动画。
        </p>
        <div className="mt-3 space-y-2">
          {EXPERT_AVATAR_STATES.map((state) => {
            const value = String(stateAvatars[state.id] || '');
            const previewUrl = stateAvatarUrls[state.id] || '';
            const error = errors.stateAvatars?.[state.id] || '';
            return (
              <div
                key={state.id}
                className="rounded-md border border-border bg-surface-alt px-3.5 py-2.5"
              >
                <div className="flex flex-col gap-2 sm:flex-row sm:items-center sm:justify-between">
                  <div className="min-w-0">
                    <div className="text-[13px] font-medium text-fg">{state.label}</div>
                    <div className="mt-0.5 text-[11px] text-fg-mute">{state.description}</div>
                  </div>
                  <div className="flex min-w-0 items-center gap-2 sm:w-[430px]">
                    {previewUrl ? (
                      <img
                        src={previewUrl}
                        alt={`${state.label}当前生效头像`}
                        className="h-8 w-8 shrink-0 rounded-md border border-border bg-surface object-cover"
                      />
                    ) : (
                      <div
                        aria-label={`${state.label}暂无生效头像`}
                        className="flex h-8 w-8 shrink-0 items-center justify-center rounded-md border border-dashed border-border bg-surface text-fg-mute"
                      >
                        <VsIcon name="eye" size={13} />
                      </div>
                    )}
                    <input
                      value={value}
                      onChange={(event) => updateStateAvatar(state.id, event.target.value)}
                      className="h-7 min-w-0 flex-1 rounded-md border border-border bg-surface px-2 text-[12px] text-fg outline-none transition placeholder:text-fg-mute focus:border-accent"
                      placeholder={`avatars/${state.id}.gif`}
                      aria-label={`${state.label}头像相对路径`}
                    />
                    <button
                      type="button"
                      disabled={!value}
                      onClick={() => updateStateAvatar(state.id, '')}
                      className="h-7 shrink-0 rounded-md border border-border px-2 text-[11px] text-fg-2 transition hover:bg-surface-hi disabled:opacity-40"
                    >
                      清除
                    </button>
                  </div>
                </div>
                {error && <p className="mt-1 text-[10px] text-danger">{error}</p>}
              </div>
            );
          })}
        </div>
      </section>
    </div>
  );
}

function capabilityStatus(option) {
  const labels = {
    available: '可用',
    connected: '已连接',
    starting: '连接中',
    disabled: '已禁用',
    disconnected: '未连接',
    failed: '连接失败',
    cancelled: '已取消',
    timed_out: '连接超时',
    missing: '已缺失',
    unavailable: '不可用',
  };
  if (option.expert_selectable && !option.globally_enabled) {
    return {
      label: '专家可启用',
      className: 'text-accent',
    };
  }
  const warning = ['starting', 'disconnected', 'failed', 'timed_out'].includes(option.status);
  const danger = option.status === 'missing';
  return {
    label: labels[option.status] || (option.available ? '可用' : '不可用'),
    className: danger ? 'text-danger' : warning ? 'text-warn' : option.available ? 'text-ok' : 'text-fg-mute',
  };
}

function capabilityDisabledReason(option) {
  const reasons = {
    globally_disabled: '全局已禁用；该专家仍可单独启用',
    not_allowed_by_global_policy: '不在全局允许范围内；该专家仍可单独启用',
    runtime_unavailable: '当前运行环境不可用',
    starting: '正在建立连接',
    connection_failed: '连接失败，请检查全局 MCP 设置',
    connection_cancelled: '连接已取消',
    connection_timed_out: '连接超时',
    unavailable: '当前不可用',
  };
  return reasons[option.disabled_reason] || option.disabled_reason;
}

function capabilitySourceLabel(source) {
  const labels = {
    global: '全局',
    workspace: '项目',
    project: '项目',
    packaged: '专家包',
  };
  return labels[source] || source;
}

function CapabilityList({
  title,
  kind,
  options,
  selected,
  inherited,
  query,
  onQuery,
  onToggleInherited,
  onToggle,
}) {
  const visible = options.filter((option) => {
    const needle = query.trim().toLocaleLowerCase();
    return !needle || [option.id, option.label, option.description, option.source]
      .some((entry) => String(entry || '').toLocaleLowerCase().includes(needle));
  });

  return (
    <section className="min-w-0 rounded-lg border border-border bg-surface">
      <div className="border-b border-border px-3 py-2.5">
        <div className="flex items-center justify-between gap-3">
          <div>
            <h3 className="text-[13px] font-semibold text-fg">{title}</h3>
            <p className="mt-0.5 text-[10px] text-fg-mute">
              {inherited ? '继承所有全局可用项' : `已选 ${selected.length} / ${options.length}`}
            </p>
          </div>
          <label className="flex items-center gap-2 text-[10px] text-fg-mute">
            继承全局
            <Toggle
              on={inherited}
              onChange={onToggleInherited}
              ariaLabel={`${title} 继承全局`}
            />
          </label>
        </div>
        <label className="relative mt-2 block">
          <span className="sr-only">搜索 {title}</span>
          <VsIcon name="search" size={12} className="pointer-events-none absolute left-2 top-1/2 -translate-y-1/2 text-fg-mute" />
          <input
            value={query}
            onChange={(event) => onQuery(event.target.value)}
            disabled={inherited}
            className="h-7 w-full rounded-md border border-border bg-surface-alt pl-7 pr-2 text-[11px] text-fg outline-none focus:border-accent disabled:opacity-50"
            placeholder={`搜索 ${title}`}
          />
        </label>
      </div>
      <div className="max-h-[248px] overflow-y-auto p-1.5">
        {visible.length > 0 ? visible.map((option) => {
          const checked = selected.includes(option.id);
          const disabled = inherited
            || ((!option.expert_selectable || !option.configurable) && !checked);
          const status = capabilityStatus(option);
          return (
            <label
              key={option.id}
              className={clsx(
                'flex min-h-11 items-start gap-2 rounded-md px-2 py-2 transition',
                disabled ? 'cursor-not-allowed opacity-55' : 'cursor-pointer hover:bg-surface-hi',
              )}
            >
              <input
                type="checkbox"
                checked={checked}
                disabled={disabled}
                onChange={() => onToggle(option.id)}
                className="mt-0.5 h-3.5 w-3.5 accent-[var(--ace-accent)]"
              />
              <span className="min-w-0 flex-1">
                <span className="flex items-center justify-between gap-2">
                  <span className="truncate text-[11px] font-medium text-fg">{option.label}</span>
                  <span className={clsx('shrink-0 text-[9px]', status.className)}>{status.label}</span>
                </span>
                <span className="mt-0.5 block truncate text-[9px] text-fg-mute">
                  {option.description || (kind === 'mcp_servers' ? option.transport : '') || option.id}
                </span>
                {(option.source || (kind === 'mcp_servers' && option.transport)) && (
                  <span className="mt-0.5 block truncate text-[9px] text-fg-mute">
                    {option.source && capabilitySourceLabel(option.source)}
                    {option.source && kind === 'mcp_servers' && option.transport ? ' · ' : ''}
                    {kind === 'mcp_servers' && option.transport ? option.transport.toUpperCase() : ''}
                  </span>
                )}
                {capabilityDisabledReason(option) && (
                  <span className="mt-0.5 block text-[9px] text-fg-mute">{capabilityDisabledReason(option)}</span>
                )}
              </span>
            </label>
          );
        }) : (
          <div className="flex h-20 items-center justify-center text-[11px] text-fg-mute">
            没有匹配的{title}
          </div>
        )}
      </div>
    </section>
  );
}

function ToolScope({
  options,
  selected,
  inherited,
  onToggleInherited,
  onToggle,
  onToggleGroup,
}) {
  const [expandedGroups, setExpandedGroups] = useState(() => new Set());
  const groups = useMemo(() => groupBuiltinToolOptions(options), [options]);
  const selectedSet = useMemo(() => new Set(selected), [selected]);
  const toggleExpanded = (groupId) => {
    setExpandedGroups((current) => {
      const next = new Set(current);
      if (next.has(groupId)) next.delete(groupId);
      else next.add(groupId);
      return next;
    });
  };

  return (
    <section className="rounded-lg border border-border bg-surface">
      <div className="flex items-center justify-between gap-4 border-b border-border px-3 py-2.5">
        <div>
          <h3 className="text-[13px] font-semibold text-fg">ACECode 本地工具</h3>
          <p className="mt-0.5 text-[10px] text-fg-mute">
            {inherited ? '继承所有全局可用工具' : `已开启 ${selected.length} / ${options.length}`}
          </p>
        </div>
        <label className="flex items-center gap-2 text-[10px] text-fg-mute">
          继承全局
          <Toggle
            on={inherited}
            onChange={onToggleInherited}
            ariaLabel="ACECode 本地工具继承全局"
          />
        </label>
      </div>
      <div role="tree" aria-label="ACECode 本地工具分类" data-expert-tool-tree="true">
        {groups.length > 0 ? groups.map((group) => {
          const expanded = expandedGroups.has(group.id);
          const selectedOptions = group.options.filter((option) => selectedSet.has(option.id));
          const mutableOptions = group.options.filter((option) => (
            selectedSet.has(option.id) || (option.expert_selectable && option.configurable)
          ));
          const selectedMutableCount = mutableOptions.filter((option) => selectedSet.has(option.id)).length;
          const checked = mutableOptions.length > 0 && selectedMutableCount === mutableOptions.length;
          const indeterminate = selectedMutableCount > 0 && !checked;
          const groupDisabled = inherited || mutableOptions.length === 0;
          const selectableIds = group.options
            .filter((option) => option.expert_selectable && option.configurable)
            .map((option) => option.id);
          const selectedIds = selectedOptions.map((option) => option.id);
          return (
            <div
              key={group.id}
              role="treeitem"
              aria-expanded={expanded}
              className="border-b border-border last:border-b-0"
            >
              <div className="flex min-h-10 items-center gap-2 px-2.5 py-1.5 hover:bg-surface-hi">
                <button
                  type="button"
                  onClick={() => toggleExpanded(group.id)}
                  aria-expanded={expanded}
                  aria-label={`${expanded ? '收起' : '展开'}${group.label}`}
                  className="flex h-7 min-w-0 flex-1 items-center gap-2 rounded px-1 text-left outline-none focus-visible:ring-1 focus-visible:ring-accent"
                >
                  <VsIcon
                    name={expanded ? 'expandDown' : 'expandRight'}
                    size={13}
                    className="shrink-0 text-fg-mute"
                  />
                  <span className="truncate text-[11px] font-medium text-fg">{group.label}</span>
                  <span className="shrink-0 text-[9px] text-fg-mute">
                    {selectedOptions.length} / {group.options.length}
                  </span>
                </button>
                <input
                  ref={(element) => {
                    if (element) element.indeterminate = indeterminate;
                  }}
                  type="checkbox"
                  checked={checked}
                  aria-checked={indeterminate ? 'mixed' : checked}
                  disabled={groupDisabled}
                  onChange={() => onToggleGroup(
                    checked ? selectedIds : selectableIds,
                    !checked,
                  )}
                  aria-label={`${checked ? '取消全选' : '全选'}${group.label}分组`}
                  className="h-3.5 w-3.5 shrink-0 accent-[var(--ace-accent)] disabled:opacity-50"
                />
              </div>
              {expanded && (
                <div role="group" className="border-t border-border bg-surface-alt pl-6">
                  {group.options.map((option) => {
                    const optionChecked = selectedSet.has(option.id);
                    const canRemove = optionChecked && !inherited;
                    const disabled = inherited
                      || (!canRemove && (!option.expert_selectable || !option.configurable));
                    const status = capabilityStatus(option);
                    return (
                      <div key={option.id} role="treeitem" className="border-l border-border">
                        <label
                          className={clsx(
                            'flex min-h-[48px] items-start gap-2.5 px-3 py-2 transition',
                            disabled ? 'cursor-not-allowed opacity-55' : 'cursor-pointer hover:bg-surface-hi',
                          )}
                        >
                          <input
                            type="checkbox"
                            checked={optionChecked}
                            disabled={disabled}
                            onChange={() => onToggle(option.id)}
                            aria-label={`${optionChecked ? '关闭' : '开启'}本地工具 ${option.label}`}
                            className="mt-0.5 h-3.5 w-3.5 shrink-0 accent-[var(--ace-accent)]"
                          />
                          <span className="min-w-0 flex-1">
                            <span className="block truncate text-[11px] font-medium text-fg">{option.label}</span>
                            <span className={clsx('mt-0.5 block truncate text-[9px]', status.className)}>
                              {capabilityDisabledReason(option) || status.label}
                            </span>
                          </span>
                        </label>
                      </div>
                    );
                  })}
                </div>
              )}
            </div>
          );
        }) : (
          <div className="flex h-20 items-center justify-center text-[11px] text-fg-mute">
            暂无可配置的本地工具
          </div>
        )}
      </div>
    </section>
  );
}

function AdvancedEditor({
  form,
  errors = {},
  updateCapabilities,
  updateCustomInstructions,
  catalog,
  loading,
  error,
  onRetry,
}) {
  const [queries, setQueries] = useState({ skills: '', mcp_servers: '' });
  const capabilities = form.capabilities || {};
  const optionGroups = useMemo(() => Object.fromEntries(CAPABILITY_KINDS.map((kind) => [
    kind,
    capabilityOptionsWithSaved(catalog[kind], capabilities[kind], kind),
  ])), [capabilities, catalog]);

  const inherited = (kind) => !Object.prototype.hasOwnProperty.call(capabilities, kind);
  const storedSelected = (kind) => normalizeStringList(capabilities[kind]);
  const defaultSelected = (kind) => optionGroups[kind]
    .filter((option) => option.default_enabled)
    .map((option) => option.id);
  const selected = (kind) => (
    inherited(kind) ? defaultSelected(kind) : storedSelected(kind)
  );
  const setInherited = (kind, on) => {
    updateCapabilities(setCapabilityScopeMode(
      capabilities,
      kind,
      on ? 'inherit' : 'custom',
      defaultSelected(kind),
    ));
  };
  const toggle = (kind, id) => updateCapabilities(toggleCapabilitySelection(capabilities, kind, id));
  const toggleToolGroup = (ids, checked) => updateCapabilities(
    setCapabilitySelectionBatch(capabilities, 'tools', ids, checked),
  );
  const total = CAPABILITY_KINDS.reduce(
    (sum, kind) => sum + (inherited(kind) ? 0 : storedSelected(kind).length),
    0,
  );

  return (
    <div data-expert-editor-advanced="true">
      <Field
        label="自定义指令"
        hint="使用该专家时代替全局自定义指令"
        error={errors.customInstructions}
        className="mb-4"
      >
        <textarea
          data-expert-custom-instructions="true"
          className={clsx(textareaClass, 'min-h-[120px]')}
          value={form.customInstructions || ''}
          onChange={(event) => updateCustomInstructions(event.target.value)}
          placeholder="例如：先给结论再给依据；引用数据时注明来源。"
        />
      </Field>
      <div className="mb-4 rounded-lg border border-border bg-surface-alt px-3.5 py-3">
        <div className="text-[13px] font-semibold text-fg">该专家的能力范围</div>
        <p className="mt-1 text-[11px] leading-5 text-fg-mute">
          已明确选择 {total} 项。显式勾选优先于全局启用/禁用状态；执行时仍受权限确认、运行模式、安全策略与沙箱约束。
        </p>
      </div>

      {loading ? (
        <div className="flex h-40 items-center justify-center text-[12px] text-fg-mute">
          <span className="ace-spinner mr-2 h-4 w-4" />
          正在读取运行时能力…
        </div>
      ) : error ? (
        <div className="flex h-40 flex-col items-center justify-center rounded-lg border border-danger bg-surface text-center">
          <p className="text-[12px] text-danger">能力目录加载失败</p>
          <p className="mt-1 max-w-[420px] text-[10px] text-fg-mute">{error}</p>
          <button type="button" onClick={onRetry} className="mt-3 h-7 rounded-md border border-border px-3 text-[11px] text-fg-2 hover:bg-surface-hi">
            重新加载
          </button>
        </div>
      ) : (
        <div className="space-y-4">
          <div className="grid grid-cols-1 gap-4 lg:grid-cols-2">
            <CapabilityList
              title="Skill"
              kind="skills"
              options={optionGroups.skills}
              selected={selected('skills')}
              inherited={inherited('skills')}
              query={queries.skills}
              onQuery={(value) => setQueries((current) => ({ ...current, skills: value }))}
              onToggleInherited={(on) => setInherited('skills', on)}
              onToggle={(id) => toggle('skills', id)}
            />
            <CapabilityList
              title="MCP"
              kind="mcp_servers"
              options={optionGroups.mcp_servers}
              selected={selected('mcp_servers')}
              inherited={inherited('mcp_servers')}
              query={queries.mcp_servers}
              onQuery={(value) => setQueries((current) => ({ ...current, mcp_servers: value }))}
              onToggleInherited={(on) => setInherited('mcp_servers', on)}
              onToggle={(id) => toggle('mcp_servers', id)}
            />
          </div>
          <ToolScope
            options={optionGroups.tools}
            selected={selected('tools')}
            inherited={inherited('tools')}
            onToggleInherited={(on) => setInherited('tools', on)}
            onToggle={(id) => toggle('tools', id)}
            onToggleGroup={toggleToolGroup}
          />
        </div>
      )}
    </div>
  );
}

function MemberPickerDialog({ form, experts, onConfirm, onClose }) {
  const [selectedIds, setSelectedIds] = useState(() => normalizeStringList(form.selectedExpertIds));
  const [query, setQuery] = useState('');
  const [tag, setTag] = useState('all');
  const candidates = useMemo(() => singleExpertsForTeam(experts, form.id), [experts, form.id]);
  const tags = useMemo(() => collectExpertTags(candidates, 'agent'), [candidates]);
  const visible = useMemo(
    () => filterExperts(candidates, { type: 'agent', query, tag }),
    [candidates, query, tag],
  );

  const toggle = (id) => setSelectedIds((current) => (
    current.includes(id) ? current.filter((item) => item !== id) : [...current, id]
  ));

  return (
    <Modal onClose={onClose} width={720} layerClassName="z-[310]" labelledBy="team-member-picker-title">
      <div data-team-expert-picker="true" className="flex max-h-[82vh] flex-col">
        <header className="flex items-start justify-between gap-3 border-b border-border px-5 py-3.5">
          <div>
            <h2 id="team-member-picker-title" className="text-[15px] font-semibold text-fg">添加专家</h2>
            <p className="mt-0.5 text-[10px] text-fg-mute">可搜索或按 Tag 筛选，一次添加多位专家。</p>
          </div>
          <button type="button" onClick={onClose} className="p-1 text-fg-mute hover:text-fg" aria-label="关闭">
            <VsIcon name="close" size={16} />
          </button>
        </header>
        <div className="border-b border-border px-5 py-3">
          <label className="relative block">
            <VsIcon name="search" size={13} className="pointer-events-none absolute left-2.5 top-1/2 -translate-y-1/2 text-fg-mute" />
            <input
              autoFocus
              value={query}
              onChange={(event) => setQuery(event.target.value)}
              className={clsx(inputClass, 'pl-8')}
              placeholder="搜索专家名称、Tag 或擅长领域"
            />
          </label>
          <div className="mt-2 flex gap-1 overflow-x-auto pb-1">
            {['all', ...tags].map((item) => (
              <button
                key={item}
                type="button"
                onClick={() => setTag(item)}
                className={clsx(
                  'h-6 shrink-0 rounded px-2 text-[10px]',
                  tag === item ? 'bg-accent-bg text-accent' : 'text-fg-mute hover:bg-surface-hi hover:text-fg',
                )}
              >
                {item === 'all' ? '全部' : item}
              </button>
            ))}
          </div>
        </div>
        <div className="flex-1 overflow-y-auto px-5 py-3">
          {visible.length > 0 ? (
            <div className="overflow-hidden rounded-lg border border-border">
              {visible.map((expert) => {
                const selected = selectedIds.includes(expert.id);
                return (
                  <button
                    key={expert.id}
                    type="button"
                    aria-pressed={selected}
                    onClick={() => toggle(expert.id)}
                    className={clsx(
                      'flex w-full items-center gap-3 border-b border-border px-3 py-2.5 text-left last:border-b-0',
                      selected ? 'bg-accent-bg' : 'bg-surface hover:bg-surface-hi',
                    )}
                  >
                    <ExpertAvatar expert={expert} size={32} />
                    <span className="min-w-0 flex-1">
                      <span className="block truncate text-[12px] font-medium text-fg">{expert.display_name}</span>
                      <span className="mt-0.5 block truncate text-[10px] text-fg-mute">
                        {expert.profession || '专家'}{expert.expertise[0] ? ` · 擅长${expert.expertise[0]}` : ''}
                      </span>
                    </span>
                    <span className={clsx(
                      'flex h-5 w-5 items-center justify-center rounded border',
                      selected ? 'border-accent bg-accent text-white' : 'border-border bg-surface-alt',
                    )}>
                      {selected && <VsIcon name="check" size={11} />}
                    </span>
                  </button>
                );
              })}
            </div>
          ) : (
            <div className="flex h-36 items-center justify-center text-[11px] text-fg-mute">没有匹配的专家</div>
          )}
        </div>
        <footer className="flex items-center justify-between gap-3 border-t border-border px-5 py-3">
          <span className="text-[11px] text-fg-mute">已选 {selectedIds.length} 人</span>
          <div className="flex gap-2">
            <button type="button" onClick={onClose} className="h-8 rounded-md border border-border px-3 text-[12px] text-fg-2 hover:bg-surface-hi">取消</button>
            <button
              type="button"
              data-ace-dialog-primary="true"
              onClick={() => onConfirm(selectedIds)}
              className="h-8 rounded-md bg-accent px-3 text-[12px] font-medium text-white hover:opacity-90"
            >
              确认添加
            </button>
          </div>
        </footer>
      </div>
    </Modal>
  );
}

function TeamMembersEditor({ form, experts, error, onChange }) {
  const [pickerOpen, setPickerOpen] = useState(false);
  const selected = selectedTeamMemberRows(form, experts);

  return (
    <div data-team-members-editor="true">
      <div className="mb-3 flex items-start justify-between gap-4">
        <div>
          <h3 className="text-[14px] font-semibold text-fg">团队成员</h3>
          <p className="mt-1 text-[11px] text-fg-mute">
            已选 {selected.length} 人 · {form.leadExpertId ? '已指定 1 位主理人' : '尚未指定主理人'}
          </p>
        </div>
        <button
          type="button"
          onClick={() => setPickerOpen(true)}
          className="flex h-8 items-center gap-1.5 rounded-md border border-border bg-surface px-3 text-[12px] text-fg-2 hover:bg-surface-hi"
        >
          <VsIcon name="add" size={13} />
          添加专家
        </button>
      </div>
      {selected.length > 0 ? (
        <div className="overflow-hidden rounded-lg border border-border">
          {selected.map((expert) => {
            const lead = form.leadExpertId === expert.id;
            const unavailableReason = expert.unavailable_reason === 'nested_team'
              ? '专家团不能作为团队成员'
              : expert.unavailable_reason === 'out_of_scope'
                ? '不在当前可选专家范围内'
                : '该专家已缺失或当前不可用';
            return (
              <div
                key={expert.id}
                data-team-member-unavailable={expert.unavailable ? 'true' : undefined}
                className="flex items-center gap-3 border-b border-border bg-surface px-3 py-3 last:border-b-0"
              >
                <ExpertAvatar expert={expert} size={34} />
                <div className="min-w-0 flex-1">
                  <div className="truncate text-[12px] font-medium text-fg">{expert.display_name}</div>
                  <div className={clsx(
                    'mt-0.5 truncate text-[10px]',
                    expert.unavailable ? 'text-danger' : 'text-fg-mute',
                  )}>
                    {expert.unavailable
                      ? unavailableReason
                      : `${expert.profession || '专家'}${expert.expertise[0] ? ` · 擅长${expert.expertise[0]}` : ''}`}
                  </div>
                </div>
                {lead && !expert.unavailable ? (
                  <span className="rounded bg-accent-bg px-2 py-1 text-[10px] text-accent">主理人</span>
                ) : !expert.unavailable ? (
                  <button
                    type="button"
                    onClick={() => onChange({ ...form, leadExpertId: expert.id })}
                    className="h-7 rounded px-2 text-[10px] text-fg-mute hover:bg-surface-hi hover:text-fg"
                  >
                    设为主理人
                  </button>
                ) : null}
                <button
                  type="button"
                  onClick={() => onChange(toggleTeamExpert(form, expert.id))}
                  className="h-7 rounded px-2 text-[10px] text-fg-mute hover:bg-danger-bg hover:text-danger"
                >
                  移除
                </button>
              </div>
            );
          })}
        </div>
      ) : (
        <button
          type="button"
          onClick={() => setPickerOpen(true)}
          className="flex h-28 w-full flex-col items-center justify-center rounded-lg border border-dashed border-border bg-surface text-fg-mute hover:bg-surface-hi"
        >
          <VsIcon name="add" size={18} />
          <span className="mt-2 text-[11px]">添加至少两位专家</span>
        </button>
      )}
      {error && <p className="mt-2 text-[10px] text-danger">{error}</p>}
      {pickerOpen && (
        <MemberPickerDialog
          form={form}
          experts={experts}
          onClose={() => setPickerOpen(false)}
          onConfirm={(ids) => {
            onChange({
              ...form,
              selectedExpertIds: ids,
              leadExpertId: ids.includes(form.leadExpertId) ? form.leadExpertId : (ids[0] || ''),
            });
            setPickerOpen(false);
          }}
        />
      )}
    </div>
  );
}

export function ExpertEditor({
  initial,
  editing = false,
  experts = [],
  workspaceHash = '',
  onClose,
  onSaved,
}) {
  const [form, setForm] = useState(initial);
  const [tab, setTab] = useState('basic');
  const [saving, setSaving] = useState(false);
  const [saveError, setSaveError] = useState('');
  const [errors, setErrors] = useState({});
  const [confirmClose, setConfirmClose] = useState(false);
  const [capabilityState, setCapabilityState] = useState({
    catalog: normalizeCapabilityCatalog({}),
    loading: initial?.type !== 'team',
    error: '',
  });
  const isTeam = form.type === 'team';
  const baseline = useMemo(() => JSON.stringify(initial), [initial]);
  const dirty = JSON.stringify(form) !== baseline;
  const tagSuggestions = useMemo(() => collectExpertTags(experts, 'all'), [experts]);

  const loadCapabilities = useCallback(async () => {
    if (isTeam) return;
    setCapabilityState((current) => ({ ...current, loading: true, error: '' }));
    try {
      const result = await api.listExpertCapabilities(workspaceHash || '__local__');
      setCapabilityState({ catalog: normalizeCapabilityCatalog(result), loading: false, error: '' });
    } catch (error) {
      setCapabilityState((current) => ({
        ...current,
        loading: false,
        error: error?.message || '无法读取运行时能力',
      }));
    }
  }, [isTeam, workspaceHash]);

  useEffect(() => { loadCapabilities(); }, [loadCapabilities]);

  const update = (key, value) => {
    setForm((current) => ({ ...current, [key]: value }));
    setErrors((current) => ({ ...current, [key]: '' }));
  };
  const requestClose = useCallback(() => {
    if (saving) return;
    if (dirty) setConfirmClose(true);
    else onClose();
  }, [dirty, onClose, saving]);

  const save = async () => {
    const nextErrors = validateExpertFormFields(form, experts);
    setErrors(nextErrors);
    if (Object.keys(nextErrors).length > 0) {
      setTab(expertEditorErrorTab(nextErrors));
      return;
    }
    setSaving(true);
    setSaveError('');
    try {
      const payload = expertPayloadFromForm(form);
      const result = editing
        ? await api.updateExpert(form.id, payload, workspaceHash)
        : await api.createExpert(payload, workspaceHash);
      await onSaved?.(result);
    } catch (error) {
      setSaveError(error?.message || `保存${isTeam ? '专家团' : '专家'}失败`);
    } finally {
      setSaving(false);
    }
  };

  const tabs = isTeam
    ? [{ id: 'basic', label: '基础信息' }, { id: 'members', label: '团队成员' }]
    : [{ id: 'basic', label: '基础信息' }, { id: 'advanced', label: '高级功能' }];
  const selectedCapabilities = CAPABILITY_KINDS.reduce(
    (sum, kind) => sum + normalizeStringList(form.capabilities?.[kind]).length,
    0,
  );

  return (
    <>
      <Modal
        onClose={requestClose}
        width="min(940px, calc(100vw - 24px))"
        dismissOnBackdrop={!saving}
        dismissOnEscape={!saving}
        labelledBy="expert-editor-title"
      >
        <div data-expert-editor="true" data-expert-editor-kind={form.type} className="flex max-h-[92vh] flex-col">
          <header className="flex items-start justify-between gap-4 border-b border-border px-5 py-3.5">
            <div>
              <h2 id="expert-editor-title" className="text-[16px] font-semibold text-fg">
                {editing ? `编辑${isTeam ? '专家团' : '专家'}` : isTeam ? '组建专家团' : '新建专家'}
              </h2>
              <p className="mt-0.5 text-[10px] text-fg-mute">
                {isTeam ? '引用已有专家，指定一位主理人；成员保留各自能力范围。' : '把身份、擅长领域、开场白和运行时能力配置在同一个专家中。'}
              </p>
            </div>
            <button type="button" onClick={requestClose} disabled={saving} className="p-1 text-fg-mute hover:text-fg disabled:opacity-50" aria-label="关闭">
              <VsIcon name="close" size={16} />
            </button>
          </header>

          <div className="border-b border-border px-5">
            <div role="tablist" className="flex h-10 gap-5">
              {tabs.map((item) => (
                <button
                  key={item.id}
                  type="button"
                  role="tab"
                  aria-selected={tab === item.id}
                  onClick={() => setTab(item.id)}
                  className={clsx(
                    'relative h-10 text-[12px] font-medium outline-none focus-visible:ring-2 focus-visible:ring-accent',
                    tab === item.id ? 'text-fg' : 'text-fg-mute hover:text-fg',
                  )}
                >
                  {item.label}
                  {item.id === 'advanced' && selectedCapabilities > 0 && (
                    <span className="ml-1 rounded bg-accent-bg px-1.5 py-0.5 text-[9px] text-accent">{selectedCapabilities}</span>
                  )}
                  {tab === item.id && <span className="absolute inset-x-0 bottom-0 h-0.5 bg-accent" />}
                </button>
              ))}
            </div>
          </div>

          <div className="flex-1 overflow-y-auto px-5 py-4">
            {tab === 'basic' && (
              <BasicEditor form={form} errors={errors} tagSuggestions={tagSuggestions} update={update} />
            )}
            {tab === 'advanced' && !isTeam && (
              <AdvancedEditor
                form={form}
                errors={errors}
                updateCapabilities={(value) => update('capabilities', value)}
                updateCustomInstructions={(value) => update('customInstructions', value)}
                catalog={capabilityState.catalog}
                loading={capabilityState.loading}
                error={capabilityState.error}
                onRetry={loadCapabilities}
              />
            )}
            {tab === 'members' && isTeam && (
              <TeamMembersEditor
                form={form}
                experts={experts}
                error={errors.members || errors.leadExpertId}
                onChange={setForm}
              />
            )}
            {saveError && (
              <div className="mt-4 rounded-md border border-danger bg-danger-bg px-3 py-2 text-[11px] text-danger">
                {saveError}
              </div>
            )}
          </div>

          <footer className="flex items-center justify-between gap-3 border-t border-border px-5 py-3">
            <span className="text-[10px] text-fg-mute">
              {dirty ? '有尚未保存的更改' : editing ? '当前内容未更改' : '填写完成后即可创建'}
            </span>
            <div className="flex gap-2">
              <button
                type="button"
                onClick={requestClose}
                disabled={saving}
                className="h-8 rounded-md border border-border px-3 text-[12px] text-fg-2 hover:bg-surface-hi disabled:opacity-50"
              >
                取消
              </button>
              <button
                type="button"
                data-ace-dialog-primary="true"
                onClick={save}
                disabled={saving}
                className="h-8 rounded-md bg-accent px-4 text-[12px] font-medium text-white hover:opacity-90 disabled:cursor-wait disabled:opacity-50"
              >
                {saving ? '保存中…' : editing ? (isTeam ? '保存专家团' : '保存专家') : (isTeam ? '创建专家团' : '创建专家')}
              </button>
            </div>
          </footer>
        </div>
      </Modal>

      {confirmClose && (
        <Modal onClose={() => setConfirmClose(false)} width={420} layerClassName="z-[330]" labelledBy="expert-unsaved-title">
          <div className="p-5">
            <h2 id="expert-unsaved-title" className="text-[15px] font-semibold text-fg">放弃未保存的更改？</h2>
            <p className="mt-2 text-[12px] leading-5 text-fg-2">关闭后，本次填写的内容和能力选择不会保存。</p>
            <div className="mt-5 flex justify-end gap-2">
              <button type="button" onClick={() => setConfirmClose(false)} className="h-8 rounded-md border border-border px-3 text-[12px] text-fg-2 hover:bg-surface-hi">继续编辑</button>
              <button type="button" data-ace-dialog-primary="true" onClick={onClose} className="h-8 rounded-md bg-danger px-3 text-[12px] font-medium text-white hover:opacity-90">放弃更改</button>
            </div>
          </div>
        </Modal>
      )}
    </>
  );
}
