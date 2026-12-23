import { desktopUiMode } from './desktopShellMode.js';
import { resolveFileLinkAbsolutePath } from './fileLinkContextMenu.js';
import { extensionForPath, filePreviewKind } from './filePreviewKind.js';
import { previewFileIdentity, previewFileLocation } from './previewTabs.js';

// 这些格式即使文件头没有零字节也不应作为源码打开。专用查看器优先。
const BINARY_EXTENSIONS = new Set([
  'zip', '7z', 'rar', 'tar', 'gz', 'tgz', 'bz2', 'xz', 'zst', 'jar', 'apk', 'iso',
  'exe', 'msi', 'dll', 'dmg', 'pkg', 'bin', 'wasm', 'class', 'pyc',
  'mp3', 'wav', 'flac', 'aac', 'm4a', 'ogg', 'mp4', 'mov', 'avi', 'mkv', 'webm',
  'psd', 'heic', 'tif', 'tiff', 'avif', 'ttf', 'otf', 'woff', 'woff2',
]);

async function needsFileManager(api, { cwd, path }, mode, signal) {
  const kind = filePreviewKind(path);
  if (kind === 'unsupported' || (kind === 'text' && BINARY_EXTENSIONS.has(extensionForPath(path)))) {
    return true;
  }
  try {
    await api.checkFilePreview(cwd, path, kind, signal);
    return false;
  } catch (error) {
    // 文件失效、权限及连接错误留给详情页原有的错误处理。
    if (signal.aborted || (error?.status !== 415 && error?.status !== 413)) return false;
    const reason = error.body?.error;
    if (reason !== 'binary') return reason === 'file too large' || reason === 'unsupported file type';
    if (mode !== 'shell') return true;
    // UTF-16 文本也含零字节，桌面详情会优先尝试可编辑解码。
    try {
      await api.checkFilePreview(cwd, path, 'editable', signal);
      return false;
    } catch (editError) {
      const code = editError?.body?.error;
      return (editError?.status === 415 && ['unsafe text', 'binary', 'file too large'].includes(code))
        || (editError?.status === 400 && code === 'unknown workspace')
        || (editError?.status === 403 && code === 'desktop file editing unavailable');
    }
  }
}

export async function navigateTranscriptFile({
  api, cwd, path, line = null, tabs = [], mode = desktopUiMode(), signal, openPreview, reveal,
}) {
  if (!path || signal.aborted) return;
  const absolute = resolveFileLinkAbsolutePath(cwd, path);
  if (mode === 'browser' || !absolute) return openPreview(path, line);

  const location = previewFileLocation({ cwd, path });
  const identity = previewFileIdentity(location);
  if (tabs.some(tab => tab.edit?.dirty && previewFileIdentity(tab) === identity)) {
    return openPreview(path, line);
  }
  const external = await needsFileManager(api, location, mode, signal);
  if (signal.aborted) return;
  if (external) return reveal({ path: absolute, kind: 'file' });
  return openPreview(path, line);
}
