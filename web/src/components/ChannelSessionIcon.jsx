import { useSyncExternalStore } from 'react';
import { channelBindings, subscribeChannelBindings } from '../lib/channelBindings.js';
import { sessionChannelLabel } from '../lib/channelsSettings.js';
import { VsIcon } from './Icon.jsx';

// 顶栏标题前的电脑图标:当前会话绑着消息通道。
export function ChannelSessionIcon({ sessionId }) {
  const label = useSyncExternalStore(
    subscribeChannelBindings,
    () => sessionChannelLabel(channelBindings(), sessionId),
  );
  return label ? (
    <span className="inline-flex shrink-0" title={label} data-channel-title-icon="true">
      <VsIcon name="computer" size={14} alt={label} className="text-accent" />
    </span>
  ) : null;
}
