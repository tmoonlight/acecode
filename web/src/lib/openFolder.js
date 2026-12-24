// 「打开文件夹」的请求与结果文案。整理路径写法、目标不在时退到上级文件夹都在原生层
// (src/base/platform/native_ui/open_in_explorer.cpp),这里只管走哪条通路和怎么说。

function parseBridgeResult(value) {
  if (typeof value !== 'string') return value ?? null;
  const text = value.trim();
  return text && text !== 'null' ? JSON.parse(text) : null;
}

function failure(error, code = '') {
  return { ok: false, code, error: String(error || '') };
}

// 桌面版主窗口走 bridge;面板窗口和兼容模式没有 bridge,走 daemon 接口。bridge 本身出错
// (不是「打不开」)时也改走接口:桌面版的 daemon 就在本机,效果相同。
export async function requestOpenFolder(path, {
  client,
  bridge = typeof window !== 'undefined' ? window.aceDesktop_openInExplorer : null,
} = {}) {
  if (typeof bridge === 'function') {
    try {
      const result = parseBridgeResult(await bridge(path));
      if (result && typeof result.ok === 'boolean') return result;
    } catch { /* 改走 daemon 接口 */ }
  }
  try {
    const result = await client.openInExplorer(path);
    return result && typeof result.ok === 'boolean' ? result : failure('empty response');
  } catch (error) {
    if (error?.status === 501) return failure(error?.body?.error, 'unsupported');
    return failure(error?.body?.error || error?.message, error?.body?.code || '');
  }
}

export function openFolderSuccessText(result) {
  if (result?.fallback === 'missing') return '原位置已不存在，已打开最近的上级文件夹';
  if (result?.fallback === 'unsupported') return '这个位置无法直接打开，已打开上级文件夹';
  return '已打开文件夹';
}

const ERROR_TEXT = {
  invalid_path: '无法打开：这不是一个完整的本机路径',
  not_found: '无法打开：原位置和它的上级文件夹都已不存在',
  unavailable: '无法打开：磁盘或网络位置没有响应',
  timeout: '无法打开：磁盘或网络位置没有响应',
  no_window: '文件管理器没有响应，请再试一次',
};

export function openFolderErrorText(result) {
  return ERROR_TEXT[result?.code] || '打开失败:' + (result?.error || '');
}
