import { Fragment, memo } from 'react';
import { useTranslation } from 'react-i18next';
import { effectiveLocale } from '../i18n/index.js';
import { ProviderIcon } from './model-settings/ProviderIcon.jsx';
import { formatUsageTokens } from '../lib/usageStats.js';

// 回复末尾栏里的本轮用量与模型,数据来自 lib/turnUsage.js。
export const TurnUsage = memo(function TurnUsage({ usage }) {
  useTranslation();
  if (!usage) return null;
  const tokens = formatUsageTokens(usage.totalTokens, effectiveLocale());
  const unit = usage.totalTokens === 1 ? 'Token' : 'Tokens';
  return (
    <span className="ace-turn-usage" data-turn-usage="true">
      <span className="inline-flex items-center gap-0.5">
        {/* Codex credits-light-16 */}
        <svg aria-hidden="true" width="1.25em" height="1.25em" viewBox="0 0 16 16">
          <path d="M10 1.95c1.15 0 2.1 0.8 2.725 1.875 0.625 1.1 1 2.575 1 4.175 0 1.6-0.375 3.075-1 4.175-0.625 1.075-1.575 1.875-2.725 1.875h-4.225v0c-1.05-0.1-1.9125-0.8625-2.5-1.875-0.625-1.1-1-2.575-1-4.175 0-1.6 0.375-3.075 1-4.175 0.5875-1.0125 1.45-1.775 2.5-1.875v0h4.225zM6 3c-0.625 0-1.275 0.4375-1.8125 1.35-0.525 0.9125-0.8625 2.2-0.8625 3.65 0 1.45 0.3375 2.7375 0.8625 3.65 0.5375 0.9125 1.1875 1.35 1.8125 1.35 0.6125 0 1.275-0.4375 1.8-1.35 0.525-0.9125 0.875-2.2 0.875-3.65 0-1.45-0.35-2.7375-0.875-3.65-0.525-0.9125-1.1875-1.35-1.8-1.35zM9.3875 10.525c-0.1625 0.6125-0.4 1.1625-0.675 1.65-0.175 0.3-0.375 0.575-0.6 0.825h1.8875c0.625 0 1.275-0.4375 1.8125-1.35 0.1875-0.325 0.35-0.7125 0.4875-1.125h-2.9125zM9.6125 6.525c0.075 0.475 0.1125 0.9625 0.1125 1.475 0 0.5125-0.0375 1-0.1125 1.475h2.95c0.075-0.4625 0.1125-0.9625 0.1125-1.475 0-0.5125-0.0375-1.0125-0.1125-1.475h-2.95zM8.1125 3c0.225 0.2375 0.425 0.525 0.6 0.825 0.275 0.4875 0.5125 1.0375 0.675 1.65h2.9125c-0.1375-0.4125-0.3-0.8-0.4875-1.125-0.5375-0.9125-1.1875-1.35-1.8125-1.35h-1.8875z" fillRule="evenodd" clipRule="evenodd" fill="currentColor"/>
        </svg>
        {usage.estimated ? `约 ${tokens} ${unit}` : `${tokens} ${unit}`}
      </span>
      {usage.models.length > 0 && (
        <span className="ace-turn-usage-model">
          {usage.models.map((model, index) => (
            <Fragment key={JSON.stringify([model.provider, model.label])}>
              {index > 0 && ' + '}
              <ProviderIcon provider={model} size="sm" className="ace-turn-provider" />
              {model.label}
            </Fragment>
          ))}
        </span>
      )}
    </span>
  );
});
