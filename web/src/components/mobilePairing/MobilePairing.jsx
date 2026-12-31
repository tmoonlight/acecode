import { useEffect, useMemo, useRef, useState } from 'react';
import { tr } from '../../i18n/index.js';
import { qrSvgModel } from '../../lib/channelsSettings.js';
import { AnchoredMenu } from '../AnchoredMenu.jsx';
import { VsIcon } from '../Icon.jsx';
import { useMobilePairing, useRemoteAvailable } from './useMobilePairing.js';

const secondary = 'rounded-lg border border-border px-4 h-8 text-[13px] hover:bg-surface-hi disabled:opacity-50';
const primary = 'rounded-lg bg-accent px-4 h-8 text-[13px] text-white hover:opacity-90 disabled:opacity-50';

function Invitation({ invitation, remote, refresh }) {
  const qr = useMemo(() => qrSvgModel(JSON.stringify(invitation)), [invitation]);
  const [now, setNow] = useState(Date.now);
  useEffect(() => {
    const timer = setInterval(() => setNow(Date.now()), 1000);
    return () => clearInterval(timer);
  }, []);
  const left = Math.max(0, invitation.expires - Math.floor(now / 1000));
  if (!left) return <button type="button" className={secondary} onClick={refresh}>{tr('刷新二维码')}</button>;
  return <>
    <div className="text-[15px] font-medium">{tr('用 ACECode 扫码配对')}</div>
    <svg role="img" aria-label={tr('手机配对二维码')} viewBox={'0 0 ' + qr.size + ' ' + qr.size}
      width="224" height="224" shapeRendering="crispEdges" className="max-w-full rounded-lg bg-white">
      <path d={qr.path} fill="black" />
    </svg>
    <div className="flex items-center gap-1.5 text-[12px] text-fg-mute">
      {!remote && <><span>{tr('同一局域网')}</span><span aria-hidden="true">·</span></>}
      <span className="tabular-nums">{Math.floor(left / 60)}:{String(left % 60).padStart(2, '0')}</span>
      <button type="button" className="p-1 rounded hover:bg-surface-hi hover:text-fg"
        aria-label={tr('刷新二维码')} onClick={refresh}><VsIcon name="refresh" size={14} /></button>
    </div>
  </>;
}

function PairingPanel({ workspace, projects, onSelect }) {
  const { result, remote, act, busy, devices, revoke, revokeError } = useMobilePairing(workspace);
  const { state } = result;
  const enabled = state !== 'disabled';
  const refresh = () => act('refresh');
  return <>
    <label className="flex items-center gap-2 rounded-lg bg-surface-alt px-3 h-9 text-[13px]">
      <VsIcon name="folder" size={16} />
      <select className="min-w-0 flex-1 truncate bg-transparent text-fg" value={workspace}
        aria-label={tr('授权工作区')} disabled={busy}
        onChange={(event) => onSelect(event.target.value)}>
        <option value="">{tr('全部项目')}</option>
        {projects.map((ws) => <option key={ws.hash} value={ws.hash}>{ws.name || ws.cwd}</option>)}
      </select>
    </label>
    {enabled && <div className="flex min-h-[164px] flex-col gap-2 items-center justify-center pt-4 text-center">
      {state === 'opening' ? <span role="status" aria-label={tr('正在连接')} className="ace-spinner" />
        : state === 'qr' ? <Invitation invitation={result.invitation} remote={remote} refresh={refresh} />
          : state === 'paired' ? <>
            <VsIcon name="check" size={28} className="text-accent" />
            <div className="font-medium">{tr('已配对')}</div>
            <button type="button" className={secondary} onClick={refresh}>{tr('配对其他设备')}</button>
          </> : <>
            <div role="status" className="text-[13px] text-fg-mute">
              {state === 'expired' ? tr('二维码已失效') : state === 'unavailable' ? tr('无法建立直连，请检查电脑网络或重启 ACECode')
                : state === 'workspace' ? tr('请选择可用的工作区') : tr('配对失败，请重试')}
            </div>
            <button type="button" className={secondary} onClick={refresh}>{tr('重新配对')}</button>
          </>}
    </div>}
    {devices.length > 0 && <details className="mt-3 text-[12px]">
      <summary className="cursor-pointer text-fg-2">{tr('已授权设备')} ({devices.length})</summary>
      {devices.map((device) => <div key={device.ref} className="mt-2 flex items-center gap-2">
        <div className="min-w-0 flex-1">
          <div className="truncate">iPhone · {device.everything ? tr('全部项目') : device.projects.join('、')}</div>
          <time className="text-fg-mute">{new Date(device.since * 1000).toLocaleString()}</time>
        </div>
        <button type="button" className={secondary} disabled={busy} onClick={() => revoke(device.ref)}>
          {tr('撤销授权')}
        </button>
      </div>)}
      {revokeError && <div role="alert">{tr('撤销失败，请重试')}</div>}
    </details>}
    <button type="button" role="switch" aria-checked={enabled} disabled={busy}
      className="mt-4 pt-4 border-t border-border w-full flex justify-between items-center text-[13px] disabled:opacity-50"
      onClick={() => act(enabled ? 'disable' : 'enable')}>
      {remote ? tr('允许手机连接') : tr('允许手机局域网连接')}
      <span aria-hidden="true" className={'w-9 h-[22px] rounded-full p-[3px] transition-colors ' + (enabled ? 'bg-accent' : 'bg-fg-mute')}>
        <span className={'block rounded-full w-4 h-4 bg-white shadow-sm transition-transform ' + (enabled ? 'translate-x-[14px]' : '')} />
      </span>
    </button>
  </>;
}

// remote = 电脑配置了公网中继,同一个二维码在外面也能扫、能连。
// 空的授权范围 = 电脑侧栏里的全部项目与任务,以后新增的项目也包括在内。
export function MobilePairing({ workspaces, onBeforeOpen }) {
  const anchorRef = useRef(null);
  const available = useRemoteAvailable();
  const [open, setOpen] = useState(false);
  const [selected, setSelected] = useState('');
  useEffect(() => { if (!available) setOpen(false); }, [available]);
  if (!available) return null;
  const projects = workspaces.filter((ws) => ws.hash && ws.hash !== '__local__' && ws.cwd !== '/');
  const workspace = projects.find((ws) => ws.hash === selected)?.hash || '';
  return <>
    <button ref={anchorRef} type="button" aria-label={tr('手机远程控制')} aria-haspopup="dialog" aria-expanded={open}
      className="w-8 h-8 shrink-0 rounded-md flex items-center justify-center text-fg-mute hover:text-fg hover:bg-surface-hi aria-expanded:bg-surface-hi aria-expanded:text-fg transition focus-visible:ring-2 focus-visible:ring-accent/20"
      onClick={() => {
        onBeforeOpen?.();
        setSelected('');
        setOpen(!open);
      }}>
      <VsIcon name="remoteControl" size={20} />
    </button>
    {open && <AnchoredMenu anchorRef={anchorRef} onClose={() => setOpen(false)} preferredPlacement="above"
      role="dialog" aria-label={tr('手机配对')} width={310}
      className="rounded-2xl border border-border bg-surface text-fg p-5 ace-shadow-lg overflow-y-auto">
      <PairingPanel key={workspace} workspace={workspace} projects={projects} onSelect={setSelected} />
    </AnchoredMenu>}
  </>;
}
