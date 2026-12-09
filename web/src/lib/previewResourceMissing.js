// 详情面板里打开的文件已经不在了(被删掉、挪走,或重新打开关闭的页签时文件早没了):
// 文件预览显示专门的失效页,而不是一行红色的「读取失败」。

// 读文件接口(/api/files/read、/api/files/blob 等)找不到文件时回 404 + { error: 'not found' }。
// 只认这个回答:单纯的 404 也可能是旧 daemon 没有这条路由,不能说成文件没了。
export function isMissingFileError(error) {
  const body = error?.body;
  return !!body && typeof body === 'object' && body.error === 'not found';
}

export function missingResourceName(path = '') {
  const parts = String(path || '').split(/[\\/]/).filter(Boolean);
  return parts[parts.length - 1] || String(path || '');
}

export function missingResourceMessage(path = '') {
  const name = missingResourceName(path);
  return name ? `「${name}」已经失效,可能已经被移动或移除` : '资源已经失效,可能已经被移动或移除';
}
