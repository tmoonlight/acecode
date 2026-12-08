// 设置 > 常规 > 侧边聊天保留时间。存在 daemon 的 web_ui.side_chat_retention 里
// (桌面版每次启动端口都变,浏览器本地存储留不住),由 App 经外观偏好控制器保存。
// 侧聊最后一次回答结束后开始计时;到期后切回那个会话时清空,停留在会话里时不清。
export const SIDE_CHAT_RETENTION_OPTIONS = Object.freeze([
  Object.freeze({ key: '30m', label: '半小时', milliseconds: 30 * 60_000 }),
  Object.freeze({ key: '1d', label: '一天', milliseconds: 24 * 60 * 60_000 }),
  Object.freeze({ key: 'forever', label: '永久', milliseconds: Infinity }),
]);
export const DEFAULT_SIDE_CHAT_RETENTION = '30m';

export function normalizeSideChatRetention(value) {
  return SIDE_CHAT_RETENTION_OPTIONS.some((option) => option.key === value)
    ? value
    : DEFAULT_SIDE_CHAT_RETENTION;
}

export function sideChatRetentionMilliseconds(value) {
  const key = normalizeSideChatRetention(value);
  return SIDE_CHAT_RETENTION_OPTIONS.find((option) => option.key === key).milliseconds;
}
