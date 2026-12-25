import { memo } from 'react';
import { useTranslation } from 'react-i18next';
import { effectiveLocale } from '../i18n/index.js';
import { formatUsageTokens } from '../lib/usageStats.js';

// 回复末尾栏里的本轮用量与模型,数据来自 lib/turnUsage.js。
export const TurnUsage = memo(function TurnUsage({ usage }) {
  useTranslation();
  if (!usage) return null;
  const tokens = formatUsageTokens(usage.totalTokens, effectiveLocale());
  const models = usage.models.join(' + ');
  return (
    <span className="ace-turn-usage" data-turn-usage="true">
      <span>{usage.estimated ? `共消耗约 ${tokens} Token` : `共消耗 ${tokens} Token`}</span>
      {models && <span className="ace-turn-usage-model">{models}</span>}
    </span>
  );
});
