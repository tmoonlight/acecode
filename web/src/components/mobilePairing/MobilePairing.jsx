import { useContext, useEffect, useMemo, useRef, useState } from 'react';
import { tr } from '../../i18n/index.js';
import { qrSvgModel } from '../../lib/channelsSettings.js';
import { DesktopAccountContext } from '../../lib/useDesktopAccount.js';
import { AnchoredMenu } from '../AnchoredMenu.jsx';
import { VsIcon } from '../Icon.jsx';
import { useMobilePairing } from './useMobilePairing.js';

const secondary = 'rounded-lg border border-border px-4 h-8 text-[13px] hover:bg-surface-hi disabled:opacity-50';
const primary = 'rounded-lg bg-accent px-4 h-8 text-[13px] text-white hover:opacity-90 disabled:opacity-50';

// logo 连白边占几格:不超过图案边长的四分之一,盖住的格子靠纠错补回来,再大就会扫不出。
// 图案的格数总是奇数,这里也取奇数,边缘才落在格线上,不会露出半截黑格。
const logoCells = (modules) => Math.floor((modules / 4 - 1) / 2) * 2 + 1;
// 短码格子少,默认的纠错刚够补 logo 盖住的部分,要用最高一档;长内容本来就有富余,再提只会更密。
const qrLevel = (content) => (content.length < 64 ? 'H' : 'M');

function Invitation({ invitation }) {
  const qr = useMemo(() => {
    // code 是短格式;没有配置中继的电脑仍给整段 JSON。
    const content = invitation.code || JSON.stringify(invitation);
    return qrSvgModel(content, qrLevel(content));
  }, [invitation]);
  const box = logoCells(qr.modules);
  const logo = box * 0.89;
  return <>
    <div className="text-[15px] font-medium">{tr('用 ACECode 扫码配对')}</div>
    <svg role="img" aria-label={tr('手机配对二维码')} viewBox={'0 0 ' + qr.size + ' ' + qr.size}
      width="224" height="224" className="max-w-full rounded-lg bg-white">
      <path d={qr.path} fill="black" shapeRendering="crispEdges" />
      <rect x={(qr.size - box) / 2} y={(qr.size - box) / 2} width={box} height={box} rx={box * 0.28} fill="white" />
      <image href="/acecode-logo.png" x={(qr.size - logo) / 2} y={(qr.size - logo) / 2} width={logo} height={logo} />
    </svg>
  </>;
}

// 电脑登录了才能连手机。没登录时不去要二维码,后台和中继也都不会给。
function SignInFirst({ account }) {
  return <div className="min-h-[164px] flex flex-col gap-3 items-center justify-center text-center">
    <div className="text-[15px] font-medium">{tr('登录后才能连接手机')}</div>
    <button type="button" className={primary} onClick={() => account.send('login')}>{tr('登录')}</button>
  </div>;
}

function PairingPanel() {
  const { result, act, busy, devices, revoke, revokeError } = useMobilePairing();
  const { state } = result;
  const enabled = state !== 'disabled';
  const refresh = () => act('refresh');
  return <>
    {/* 等新码时和二维码一样高,到期自动换码弹窗才不会缩一下再撑开。 */}
    {enabled && <div className={(state === 'opening' ? 'min-h-[255px]' : 'min-h-[164px]')
      + ' mb-4 flex flex-col gap-2 items-center justify-center text-center'}>
      {state === 'opening' ? <span role="status" aria-label={tr('正在连接')} className="ace-spinner" />
        : state === 'qr' ? <Invitation invitation={result.invitation} />
          : state === 'paired' ? <>
            <VsIcon name="check" size={28} className="text-accent" />
            <div className="font-medium">{tr('已配对')}</div>
            <button type="button" className={secondary} onClick={refresh}>{tr('配对其他设备')}</button>
          </> : <>
            <div role="status" className="text-[13px] text-fg-mute">
              {state === 'expired' ? tr('二维码已失效') : state === 'unavailable' ? tr('无法连接，请检查电脑网络')
                : state === 'account' ? tr('请先登录 ACECode 账号') : state === 'full' ? tr('此账号连接的电脑已达上限')
                : state === 'elsewhere' ? tr('这台电脑上另一个 ACECode 正连着手机，关掉它再重试')
                : state === 'blocked' ? tr('此账号的手机连接已被停用') : tr('配对失败，请重试')}
              {state === 'blocked' && result.until > 0
                && <div className="mt-1">{tr('恢复时间')} {new Date(result.until * 1000).toLocaleString()}</div>}
            </div>
            <button type="button" className={secondary} onClick={refresh}>{tr('重新配对')}</button>
          </>}
    </div>}
    {devices.length > 0 && <details className="mb-4 text-[12px]">
      <summary className="cursor-pointer text-fg-2">{tr('已授权设备')} ({devices.length})</summary>
      {devices.map((device) => <div key={device.ref} className="mt-2 flex items-center gap-2">
        <div className="min-w-0 flex-1">
          <div className="truncate">iPhone{device.everything ? '' : ' · ' + device.projects.join('、')}</div>
          <time className="text-fg-mute">{new Date(device.since * 1000).toLocaleString()}</time>
        </div>
        <button type="button" className={secondary} disabled={busy} onClick={() => revoke(device.ref)}>
          {tr('撤销授权')}
        </button>
      </div>)}
      {revokeError && <div role="alert">{tr('撤销失败，请重试')}</div>}
    </details>}
    <button type="button" role="switch" aria-checked={enabled} disabled={busy}
      className={'w-full' + (enabled || devices.length ? ' pt-4 border-t border-border' : '') + ' flex justify-between items-center text-[13px] disabled:opacity-50'}
      onClick={() => act(enabled ? 'disable' : 'enable')}>
      {tr('允许手机连接')}
      <span aria-hidden="true" className={'w-9 h-[22px] rounded-full p-[3px] transition-colors ' + (enabled ? 'bg-accent' : 'bg-fg-mute')}>
        <span className={'block rounded-full w-4 h-4 bg-white shadow-sm transition-transform ' + (enabled ? 'translate-x-[14px]' : '')} />
      </span>
    </button>
  </>;
}

// 手机看到的就是电脑侧栏里的全部项目与任务。开关管所有手机:关掉立刻断开,再打开时配对过的手机不用重扫。
export function MobilePairing({ onBeforeOpen }) {
  const anchorRef = useRef(null);
  // 和快捷菜单里的「登录」同一个条件:后台连得上 acecode.cc。不要在这里另外探测。
  const account = useContext(DesktopAccountContext);
  const available = !!account?.available
    && typeof window.aceDesktop_mobilePairing === 'function';
  const [open, setOpen] = useState(false);
  useEffect(() => { if (!available) setOpen(false); }, [available]);
  if (!available) return null;
  return <>
    <button ref={anchorRef} type="button" aria-label={tr('手机远程控制')} aria-haspopup="dialog" aria-expanded={open}
      className="w-8 h-8 shrink-0 rounded-md flex items-center justify-center text-fg-mute hover:text-fg hover:bg-surface-hi aria-expanded:bg-surface-hi aria-expanded:text-fg transition focus-visible:ring-2 focus-visible:ring-accent/20"
      onClick={() => {
        onBeforeOpen?.();
        setOpen(!open);
      }}>
      <VsIcon name="phoneLink" size={20} />
    </button>
    {open && <AnchoredMenu anchorRef={anchorRef} onClose={() => setOpen(false)} preferredPlacement="above"
      role="dialog" aria-label={tr('手机配对')} width={310}
      className="rounded-2xl border border-border bg-surface text-fg p-5 ace-shadow-lg overflow-y-auto">
      {account.account ? <PairingPanel key={account.account.id} /> : <SignInFirst account={account} />}
    </AnchoredMenu>}
  </>;
}
