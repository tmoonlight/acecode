## ADDED Requirements

### Requirement: macOS system proxy settings

When `proxy_mode == "auto"` on macOS and no proxy environment variable is set, ACECode SHALL read the proxies configured in System Settings > Network > Proxies. An `https` or `wss` target SHALL use the enabled Secure Web Proxy (HTTPS) entry, an `http` or `ws` target SHALL use the enabled Web Proxy (HTTP) entry, and a target without a matching entry SHALL use the enabled SOCKS entry as `socks5h://`. An entry whose switch is off SHALL be ignored even when its host is still stored. The exceptions list and "Exclude simple hostnames" SHALL bypass these manual proxies. The source SHALL be `macos-system`. A proxy environment variable SHALL take precedence over the system settings.

#### Scenario: Proxy app turns on the system proxy

- **WHEN** the system has HTTP and HTTPS proxies set to `127.0.0.1:7890` and no proxy environment variable is set
- **THEN** the effective proxy for `https://api.example.com` is `http://127.0.0.1:7890` with source `macos-system`

#### Scenario: Only the HTTP proxy is enabled

- **WHEN** only Web Proxy (HTTP) is enabled
- **THEN** an `https` target connects directly

#### Scenario: Only SOCKS is enabled

- **WHEN** only the SOCKS proxy `127.0.0.1:7891` is enabled
- **THEN** the effective proxy for an `https` target is `socks5h://127.0.0.1:7891`

#### Scenario: Switch off with the host left behind

- **WHEN** every proxy switch is off but hosts and ports are still stored
- **THEN** no system proxy is used

#### Scenario: Environment variable is set

- **WHEN** `HTTPS_PROXY` is set and the system also has a proxy configured
- **THEN** the effective proxy is the one from `HTTPS_PROXY`

### Requirement: macOS PAC and auto discovery

When the macOS system settings enable Automatic Proxy Configuration or Auto Proxy Discovery, ACECode SHALL evaluate the proxy for each target URL through the system PAC evaluator, passing only the scheme, host and port of the target. A direct result SHALL connect directly. A proxy list SHALL use its first usable entry with source `macos-pac`. Evaluation SHALL give up after eight seconds. When evaluation fails or times out, ACECode SHALL fall back to the manually configured system proxy and SHALL remember the failure for five minutes.

#### Scenario: PAC returns a proxy

- **WHEN** the system PAC script returns `PROXY 10.0.0.1:3128; DIRECT` for `https://www.so.com/s?q=x`
- **THEN** the effective proxy for that URL is `http://10.0.0.1:3128` with source `macos-pac`
- **AND** the script receives `https://www.so.com/` without the path or query

#### Scenario: PAC returns DIRECT

- **WHEN** the PAC script returns `DIRECT` for an intranet host
- **THEN** the request connects directly even if a manual system proxy is also configured

#### Scenario: PAC returns SOCKS

- **WHEN** the PAC script returns `SOCKS 10.0.0.2:1080`
- **THEN** the effective proxy is `socks5h://10.0.0.2:1080`

#### Scenario: PAC cannot be evaluated in time

- **WHEN** the script does not produce a result within eight seconds and a manual system proxy is configured
- **THEN** the effective proxy is the manual system proxy
- **AND** further requests within five minutes do not evaluate the script again

### Requirement: System proxy changes apply without a restart

On macOS in `auto` mode, when the system proxy settings change after startup, the next proxy resolution SHALL detect the settings again and SHALL clear the unreachable-proxy fallback and the remembered PAC failure. While a session override is active the change SHALL be applied when the override is reset. `manual` and `off` modes SHALL ignore system changes.

#### Scenario: Proxy turned on after startup

- **WHEN** ACECode started with no system proxy and the user then turns on a system proxy
- **THEN** the next request uses that proxy

#### Scenario: Proxy became reachable

- **WHEN** the configured proxy was unreachable at startup, ACECode fell back to direct, and the system proxy settings change afterwards
- **THEN** the fallback is cleared and the proxy is probed again on the next request

### Requirement: Bypass entries for address blocks and wildcards

A bypass list entry containing `/` SHALL be treated as an address block and SHALL match only when the target host is an IP literal inside that block; omitted trailing IPv4 octets SHALL be read as zero (`169.254/16` is `169.254.0.0/16`). An entry containing `*` SHALL be matched as a wildcard against the whole host name. These rules SHALL apply to the system exceptions list, `NO_PROXY` and `proxy_no_proxy` on every platform.

#### Scenario: Address block

- **WHEN** the bypass list contains `10.0.0.0/8`
- **THEN** `10.1.2.3` connects directly and `intranet.corp` is not affected by that entry

#### Scenario: Abbreviated block

- **WHEN** the bypass list contains `169.254/16`
- **THEN** `169.254.10.20` connects directly and `169.0.0.254` does not match

#### Scenario: Wildcard

- **WHEN** the bypass list contains `192.168.*`
- **THEN** `192.168.3.20` connects directly

### Requirement: Proxy sign-in with the current login on macOS

When a proxy asks for authentication and no credential is saved for it, requests that attach proxy authentication SHALL answer a Negotiate challenge with the Kerberos ticket of the current macOS login, without asking the user and without sending a user name or password.

#### Scenario: Kerberos proxy and a valid ticket

- **WHEN** the proxy answers 407 offering Negotiate and the login has a Kerberos ticket
- **THEN** the request passes the proxy and no sign-in prompt appears

#### Scenario: No ticket

- **WHEN** the proxy offers Negotiate and the machine has no Kerberos ticket
- **THEN** the request ends with the 407 result promptly, no Basic or NTLM credential is sent, and the existing sign-in prompt is raised

#### Scenario: Proxy offers only Basic

- **WHEN** the proxy offers only Basic
- **THEN** nothing is sent automatically and the existing sign-in prompt is raised
