// 用桌面版托管方式起的测试后台会读本机真实的登录凭据,而且一打开页面就去续期:正在用的桌面版会被顶掉,
// 几个脚本并行、测完就结束进程时,整个登录都会作废(2026-12-24 发生过,docs/desktop-account.md)。
// 后台只有收到页面的账号请求才去读凭据,所以在页面这边拦下,回答「没有登录」。每个新开的页面(或 context)都要先调用。
// blocked.count 是拦下的次数,脚本结束时检查它不是 0:接口改了名字、没拦住,就当失败。
export const blocked = { count: 0 };
export const withoutAccount = (target) => target.route(/\/api\/desktop\/account(\/|\?|$)/, (route) => {
  blocked.count += 1;
  return route.fulfill({ json: { available: false, pending: false, account: null, persistent: true, error: '', revision: 0 } });
});
