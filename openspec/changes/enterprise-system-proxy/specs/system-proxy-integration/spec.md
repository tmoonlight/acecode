## ADDED Requirements

### Requirement: Windows PAC and auto-detect

When `proxy_mode == "auto"` on Windows and the current user's system proxy settings enable automatic detection or name a setup script URL, ACECode SHALL evaluate the proxy for each target URL through WinHTTP. A `DIRECT` result SHALL connect directly. A proxy list result SHALL use its first entry with source `windows-pac`. When evaluation fails, ACECode SHALL fall back to the manually configured system proxy, then the registry, then environment variables, and SHALL remember the failure for five minutes.

#### Scenario: PAC returns a proxy

- **WHEN** the system setup script returns `PROXY 10.0.0.1:3128; DIRECT` for `https://www.so.com/s?q=x`
- **THEN** the effective proxy for that URL is `http://10.0.0.1:3128` with source `windows-pac`

#### Scenario: PAC returns DIRECT

- **WHEN** the system setup script returns `DIRECT` for an intranet host
- **THEN** the request connects directly even if a manual system proxy is also configured

#### Scenario: PAC cannot be downloaded

- **WHEN** the setup script URL is unreachable and a manual system proxy `proxy.corp:8080` is configured
- **THEN** the effective proxy is `http://proxy.corp:8080`
- **AND** further requests within five minutes do not retry the script download

#### Scenario: Evaluation does not block other requests

- **WHEN** one request is waiting for a slow setup script
- **THEN** requests resolved by session override, `off` mode, or `manual` mode return without waiting for it

### Requirement: SOCKS entry in the system proxy string

A `socks=host:port` entry in the Windows proxy string SHALL be used as SOCKS4 for schemes that have no entry of their own. An explicit scheme in the entry SHALL be kept.

#### Scenario: Only SOCKS is configured

- **WHEN** the system proxy string is `socks=10.0.0.2:1080`
- **THEN** the effective proxy for an https URL is `socks4://10.0.0.2:1080`

#### Scenario: Scheme entry wins over SOCKS

- **WHEN** the system proxy string is `https=10.0.0.3:443;socks=10.0.0.2:1080`
- **THEN** the effective proxy for an https URL is `http://10.0.0.3:443`

### Requirement: Network proxy settings in the Web UI

The daemon SHALL expose `GET /api/config/network` and `PUT /api/config/network` for `proxy_mode`, `proxy_url`, and `proxy_no_proxy`. GET SHALL redact the password in `proxy_url`. PUT SHALL reject `manual` without a parseable URL, SHALL keep the stored URL when it receives the redacted form, and SHALL apply the change to the running daemon immediately. Other daemons on the same machine SHALL apply it before their next message.

#### Scenario: Switch to manual SOCKS5

- **WHEN** the user saves mode `manual` with `socks5://10.0.0.2:1080`
- **THEN** config.json stores it and the next web search in this daemon uses that proxy

#### Scenario: Redacted credentials round-trip

- **WHEN** config.json has `http://alice:secret@proxy:8080` and the page saves `http://alice:***@proxy:8080` back unchanged
- **THEN** the stored URL keeps the original password
