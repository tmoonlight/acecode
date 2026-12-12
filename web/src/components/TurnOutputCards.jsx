// 回合末尾的文件卡片(仿 Codex 回复末尾的 resource-card):类型图标 + 文件名 + 类型,
// 悬停时类型换成「打开预览」;点整张卡在右侧预览打开。卡片根节点带 data-file-path,
// 右键沿用对话里文件链接的菜单(打开文件夹、复制路径、添加到会话)。
//
// 收集与筛选在 lib/turnOutputCards.js,有 Node 单测。

import { memo, useState } from 'react';
import { useTranslation } from 'react-i18next';
import { splitOutputCards } from '../lib/turnOutputCards.js';
import { FileTypeIcon } from './Icon.jsx';

export const TurnOutputCards = memo(function TurnOutputCards({ files, onOpenFile }) {
  useTranslation();
  const [expanded, setExpanded] = useState(false);
  const { visible, hiddenCount, collapsible } = splitOutputCards(files, expanded);
  if (visible.length === 0) return null;

  return (
    <div className="ace-output-cards" data-chat-turn-outputs="true">
      {visible.map((file) => (
        <div
          key={file.key}
          className="ace-output-card"
          data-file-path={file.path}
          data-file-kind="file"
        >
          <button
            type="button"
            className="ace-output-card-target"
            onClick={() => onOpenFile?.(file.path)}
            title={file.path}
          >
            <span className="sr-only"><span>打开预览</span> {file.name}</span>
          </button>
          <span className="ace-output-card-icon" aria-hidden="true">
            <FileTypeIcon path={file.name} size={24} />
          </span>
          <span className="ace-output-card-text" aria-hidden="true">
            <span className="ace-output-card-name">{file.name}</span>
            <span className="ace-output-card-type">{file.typeLabel}</span>
            <span className="ace-output-card-hover"><span>打开预览</span></span>
          </span>
          <span className="ace-output-card-open" aria-hidden="true">打开</span>
        </div>
      ))}
      {collapsible && (
        <button
          type="button"
          className="ace-turn-files-toggle"
          onClick={() => setExpanded((v) => !v)}
        >
          {expanded ? '收起' : `展开查看剩余 ${hiddenCount} 个文件`}
        </button>
      )}
    </div>
  );
});
