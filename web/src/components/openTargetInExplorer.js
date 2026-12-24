import { api } from '../lib/api.js';
import {
  openFolderErrorText, openFolderSuccessText, requestOpenFolder,
} from '../lib/openFolder.js';
import { copyTextToSystemClipboard } from '../lib/systemClipboard.js';
import { toast } from './Toast.jsx';

// 超过这么久还没有结果就先说一声,网络位置连不上时可能要等十几秒。
const SLOW_NOTICE_MS = 2500;

// 界面上所有「打开文件夹 / 在资源管理器中显示」都走这里。返回是否打开成功。
export async function openTargetInExplorer(openTarget, client = api) {
  const path = openTarget?.path || '';
  if (!path) {
    toast({ kind: 'err', text: '无法打开:路径为空' });
    return false;
  }
  const slowNotice = setTimeout(() => toast({ kind: 'info', text: '正在等待文件夹打开…' }), SLOW_NOTICE_MS);
  let result;
  try {
    result = await requestOpenFolder(path, { client });
  } finally {
    clearTimeout(slowNotice);
  }
  if (result.ok) {
    toast({ kind: 'ok', text: openFolderSuccessText(result) });
    return true;
  }
  if (result.code === 'unsupported') {
    // 不是桌面版带起来的 daemon,打不开本机文件夹:把路径交给用户,不当成失败。
    const copied = await copyTextToSystemClipboard(path);
    toast(copied.ok ? { kind: 'ok', text: '路径已复制:' + path } : { kind: 'info', text: path });
    return false;
  }
  toast({
    kind: 'err',
    text: openFolderErrorText(result),
    duration: 8000,
    dismissible: true,
    actions: [{
      label: '复制路径',
      errorText: '复制失败:',
      onClick: async () => {
        const copied = await copyTextToSystemClipboard(path);
        if (!copied.ok) throw new Error(copied.error);
      },
    }],
  });
  return false;
}
