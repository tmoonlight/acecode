#include "desktop_account_callback.hpp"
#include "utils/token.hpp"

namespace acecode::web {
namespace {

// The system browser has no daemon credentials. Keep the page self-contained
// and never interpolate the callback URL, authorization code or account data.
std::string login_success_page(const std::string& nonce) {
    return R"html(<!doctype html>
<html lang="zh-CN">
<head>
  <meta charset="utf-8">
  <meta name="viewport" content="width=device-width, initial-scale=1">
  <title>登录成功 - ACECode</title>
  <style nonce=")html" + nonce + R"html(">
    :root {
      color-scheme: light dark;
      --ace-bg: rgb(245 245 242);
      --ace-surface: white;
      --ace-border: rgb(226 226 222);
      --ace-fg: rgb(26 26 26);
      --ace-fg-mute: rgb(96 96 96);
      --ace-accent: rgb(37 99 235);
      --ace-ok: rgb(22 163 74);
      --ace-shadow: 0 8px 32px rgb(0 0 0 / 6%);
      --font-sans: -apple-system, BlinkMacSystemFont, "PingFang SC", "Segoe UI", sans-serif;
    }
    @media (prefers-color-scheme: dark) {
      :root {
        --ace-bg: rgb(15 15 15);
        --ace-surface: rgb(26 26 26);
        --ace-border: rgb(51 51 51);
        --ace-fg: rgb(245 245 242);
        --ace-fg-mute: rgb(191 191 191);
      }
    }
    * { box-sizing: border-box; }
    body {
      margin: 0; min-height: 100vh; padding: 20px;
      display: grid; place-items: center; text-align: center;
      background: var(--ace-bg); color: var(--ace-fg); font: 15px/1.6 var(--font-sans);
    }
    main {
      width: min(100%, 380px); padding: 40px clamp(20px, 7vw, 40px);
      background: var(--ace-surface); border: 1px solid var(--ace-border);
      border-radius: 20px; box-shadow: var(--ace-shadow);
    }
    svg { display: block; margin: 0 auto; }
    h1 { margin: 20px 0 6px; font-size: 24px; line-height: 1.4; }
    p { margin: 0; color: var(--ace-fg-mute); }
    .action { margin-top: 28px; min-height: 44px; display: grid; align-items: center; }
    button {
      min-height: 44px; border: 0; border-radius: 9px; font: inherit;
      color: white; background: var(--ace-accent); cursor: pointer;
    }
    button:hover { filter: brightness(.94); }
    button:active { filter: brightness(.86); }
    button:focus-visible { outline: 2px solid var(--ace-accent); outline-offset: 3px; }
  </style>
</head>
<body>
  <main>
    <!-- Compact version of assets/branding/acecode-icon.svg with a success badge. -->
    <svg aria-hidden="true" width="72" height="72" viewBox="0 0 576 576" fill="none">
      <defs>
        <linearGradient id="tile" x1="0" y1="0" x2="80%" y2="100%">
          <stop stop-color="rgb(56 213 247)"/>
          <stop offset=".7" stop-color="var(--ace-accent)"/>
          <stop offset="1" stop-color="rgb(8 42 82)"/>
        </linearGradient>
      </defs>
      <rect x="20" y="20" width="472" height="472" rx="112" fill="url(#tile)"/>
      <path fill="white" fill-rule="evenodd" d="M73 384L164.5 139.5Q171 121 192 121H210Q231 121 237.5 139.5L329 384H265L245.7 326H154.3L135 384ZM174.7 266H225.3L200.3 190.8Z"/>
      <path d="M348 203L431 256L348 309" stroke="rgb(103 232 249)" stroke-width="38" stroke-linecap="square"/>
      <circle cx="448" cy="448" r="112" fill="var(--ace-ok)" stroke="var(--ace-surface)" stroke-width="24"/>
      <path d="M402 448L434 480L495 416" stroke="white" stroke-width="24" stroke-linecap="round" stroke-linejoin="round"/>
    </svg>
    <h1>登录成功</h1>
    <p>请返回 ACECode 继续使用。</p>
    <div class="action" role="status">
      <button type="button" hidden>关闭此页面</button>
      <span id="manual">请手动关闭此标签页。</span>
    </div>
  </main>
  <script nonce=")html" + nonce + R"html(">
    const button = document.querySelector('button');
    const manual = document.getElementById('manual');
    button.addEventListener('click', () => {
      // Leave instructions in place if the browser declines close().
      button.hidden = true;
      manual.hidden = false;
      window.close();
    });
    manual.hidden = true;
    button.hidden = false;
    history.replaceState(null, '', location.pathname);
  </script>
</body>
</html>)html";
}

} // namespace

crow::response desktop_account_callback_response(bool success) {
    crow::response response(success ? 200 : 400);
    response.add_header("Cache-Control", "no-store");
    response.add_header("Referrer-Policy", "no-referrer");
    if (!success) {
        response.add_header("Content-Type", "text/plain; charset=utf-8");
        response.body = "登录未完成，请返回 ACECode 重试。";
        return response;
    }

    const auto nonce = generate_auth_token();
    response.add_header("Content-Type", "text/html; charset=utf-8");
    response.add_header("Content-Security-Policy",
        "default-src 'none'; base-uri 'none'; frame-ancestors 'none'; form-action 'none'; "
        "style-src 'nonce-" + nonce + "'; script-src 'nonce-" + nonce + "'");
    response.body = login_success_page(nonce);
    return response;
}

} // namespace acecode::web
