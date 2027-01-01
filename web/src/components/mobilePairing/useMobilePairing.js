import { useEffect, useRef, useState } from 'react';

// Keep bridge mutations ordered even across a close/reopen.
let pending = Promise.resolve();
function request(args) {
  pending = pending.then(async () => {
    const result = await window.aceDesktop_mobilePairing(args);
    return typeof result === 'string' ? JSON.parse(result) : result;
  }).catch(() => ({ state: 'error' }));
  return pending;
}

export function useMobilePairing() {
  const [result, setResult] = useState({ state: 'opening' });
  const [generation, setGeneration] = useState(0);
  const [busy, setBusy] = useState(false);
  const [devices, setDevices] = useState([]);
  const [revokeError, setRevokeError] = useState(false);
  const invitation = useRef(null);
  const current = useRef(null);
  const enable = useRef(false);
  useEffect(() => {
    const id = Array.from(crypto.getRandomValues(new Uint8Array(16)),
      (byte) => byte.toString(16).padStart(2, '0')).join('');
    invitation.current = id;
    let timer;
    let epoch = 0;
    let expires = Infinity;
    function update(value, version) {
      if (version !== epoch) return;
      if (Array.isArray(value.devices)) setDevices(value.devices);
      if (value.state === 'qr') expires = value.invitation.expires;
      // 到时间了就换一张新的。没到时间就失效,是另一个窗口出了新码:再换会把它顶掉,两边换个不停。
      if (value.state === 'expired' && Date.now() / 1000 >= expires) {
        setGeneration((n) => n + 1);
        return;
      }
      if (value.state !== 'waiting') setResult(value);
      if (['opening', 'qr', 'waiting'].includes(value.state)) {
        timer = setTimeout(() => run('status'), value.state === 'opening' ? 240 : 550);
      }
    }
    async function run(action, extra) {
      clearTimeout(timer);
      const version = ++epoch;
      const response = await request({ action, id, ...extra });
      if (version === epoch) {
        setBusy(false);
        update(response, version);
      }
    }
    current.current = run;
    setResult({ state: 'opening' });
    void run('begin', { enable: enable.current });
    enable.current = false;
    return () => {
      ++epoch;
      clearTimeout(timer);
      current.current = null;
      invitation.current = null;
      void request({ action: 'cancel', id });
    };
  }, [generation]);

  function act(action) {
    if (busy) return;
    if (action === 'enable' || action === 'refresh') {
      enable.current = action === 'enable';
      setGeneration((n) => n + 1);
      return;
    }
    setBusy(true);
    void current.current?.(action);
  }
  async function revoke(ref) {
    const id = invitation.current;
    setRevokeError(false);
    const reply = await request({ action: 'revoke', id, ref });
    if (id !== invitation.current) return;
    if (Array.isArray(reply.devices)) {
      setDevices(reply.devices);
      if (!reply.devices.length && result.state === 'paired') act('refresh');
    } else setRevokeError(true);
  }
  return { result, act, busy, devices, revoke, revokeError };
}
