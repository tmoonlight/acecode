import React, { useState } from 'react';
import { Modal } from './Modal.jsx';
import { VsIcon } from './Icon.jsx';
import { tr } from '../i18n/index.js';

export function AdvisorDialog({ models, current, fullText, unsupported, onClose, onPick }) {
  const [full, setFull] = useState(fullText);
  const [pending, setPending] = useState(false);
  const [error, setError] = useState('');
  const choices = models.filter((model) => model.provider !== 'codex' && !model.deleted);
  const select = async (name) => {
    if (pending) return;
    setPending(true);
    setError('');
    try {
      await onPick(name ? (full ? '--full ' : '--compact ') + name : 'off');
      onClose();
    } catch (e) {
      setError(e.message || String(e));
      setPending(false);
    }
  };
  return (
    <Modal width={420} onClose={onClose} dismissOnBackdrop={false} dismissOnEscape={!pending}
      labelledBy="advisor-title">
      <div className="p-4">
        <div className="flex items-center justify-between mb-3">
          <h2 id="advisor-title" className="text-[15px] font-semibold">{tr('advisor.title')}</h2>
          <button type="button" aria-label={tr('advisor.close')} onClick={onClose} disabled={pending}
            className="rounded-md p-1 text-fg-mute hover:bg-surface-hi hover:text-fg">
            <VsIcon name="close" size={16} />
          </button>
        </div>
        {!unsupported && choices.length > 0 && (
          <>
            <div className="flex gap-1 p-1 rounded-lg bg-surface-alt mb-2">
              {[false, true].map((value) => (
                <button type="button" key={String(value)} disabled={pending} aria-pressed={full === value}
                  className={'flex-1 rounded-md py-1.5 text-[13px] ' + (full === value
                    ? 'bg-surface text-accent shadow-sm' : 'text-fg-mute hover:text-fg')}
                  onClick={() => setFull(value)}>{tr(value ? 'advisor.full' : 'advisor.compact')}</button>
              ))}
            </div>
            <p className="text-[12px] leading-relaxed text-fg-mute mb-3">{tr('advisor.notice')}</p>
          </>
        )}
        <div className="max-h-[46vh] overflow-auto ace-scrollbar">
          {unsupported || !choices.length ? (
            <div className="py-2 text-[13px] text-fg-mute">{tr(unsupported ? 'advisor.unsupported' : 'advisor.empty')}</div>
          ) : choices.map((model) => (
            <button type="button" key={model.name} disabled={pending}
              aria-pressed={current === model.name && fullText === full}
              onClick={() => select(model.name)}
              className="flex w-full items-center gap-3 text-left px-3 py-2 rounded-md text-[13px] hover:bg-surface-hi aria-pressed:bg-accent-bg aria-pressed:text-accent">
              <span className="flex-1 break-all">{model.name}</span>
              <span className="text-[12px] text-fg-mute truncate max-w-[45%]">{model.models_dev_provider_id || model.provider}</span>
            </button>
          ))}
        </div>
        {error && <div className="mt-2 text-[12px] text-danger" role="alert">{error}</div>}
        <div className="mt-3 pt-2 border-t border-border">
          <button type="button" disabled={pending} onClick={() => select('')}
            className="w-full px-3 py-2 text-left text-[13px] rounded-md hover:bg-surface-hi aria-pressed:text-accent"
            aria-pressed={!current}>{tr('advisor.off')}</button>
        </div>
      </div>
    </Modal>
  );
}
