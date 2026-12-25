# ACECode 官方远端服务

[主题工坊](https://acecode.cc/workshop/)和[插件市场](https://acecode.cc/workshop/#plugins)共用一个 ASP.NET Core 10 服务。官网 Caddy 在 443 端口终止 TLS，按路径转发给回环地址 `127.0.0.1:17777`。本项目维护官方服务端代码，初始工坊代码和网页取自独立版 Acecode.Workshop。公司版、旧 IIS 服务和升级 CDN 各自独立运行。

| 官网路径 | 用途 |
| --- | --- |
| `POST /feedback/` | 用户主动提交反馈，仅写入 |
| `/workshop/`、`/workshop/admin` | 市场和审核管理 |
| `/workshop/api/themes`、`/workshop/api/plugins` | 已公开目录、投稿和按摘要下载 |
| `GET /workshop/api/plugins/{key}/icon` | 目录项有 `icon_url` 时可用，与下载接口共用审核权限 |
| `/workshop/health` | 检查进程和审核状态 |
| `/themes/catalog-v2.json`、`/themes/catalog.json` | 内置主题目录及相对资源 |

官网兼容带 `User-Agent: acecode-feedback` 的 `POST /` 和 `POST /aupdate/`，也支持 `/aupdate/themes/*`。原有 GET 首页、升级清单和版本包路径保持不变。客户端的自建服务规则见[配置接口](../../docs/daemon-api.md#get-apiconfigupgrade)。

## 反馈存储

客户端使用 `User-Agent: acecode-feedback`，以 multipart/form-data 发送文件 `file` 和完全相同的文件名字段 `filename`。支持 `acecode_feedback_*.zip` 和 `acecode-feedback-*.zip`。每份至多 64 MiB。只检查 ZIP 结构，不解压。原子写入成功后返回 201 和 `{"success":true,"filename":"...","size":1234}`。服务端给文件名加唯一后缀，超长名称只保留前缀。

生产数据目录为 `/var/lib/acecode-remote`，由 systemd 管理，权限 0700。诊断包仅在其 `feedback/` 子目录中，权限 0600，可能包含日志、会话和请求轨迹。仅通过受控的服务器访问读取，禁止将目录映射成公开文件站。服务不会上传历史日志、自动清空归档或在响应里返回磁盘路径。

单进程限制两个并发上传，每来源 IP 每分钟 20 次。收到 429 可稍后重试。收件箱上限 512 MiB 或 4096 份，磁盘预留 2 GiB，另为临时文件预留空间。收到 507 时检查 `df -h /var/lib` 和 `du -sh /var/lib/acecode-remote/feedback`，按运维要求安全转存后再重试。服务不自动删除旧反馈。

## 工坊审核

工坊从插件根目录的 `icon.png`、`icon.webp` 或 `icon.jpg` 提取不超过 1 MiB 的位图。升级后首次启动会为旧包补齐 `icon.bin`，空文件代表无可用图标。原 ZIP 和审核记录保持不变。

首次启动生成独立的 `admin-key.txt`，仅在服务器私有目录内读取。通过 HTTPS 访问[审核页](https://acecode.cc/workshop/admin)。管理员 Cookie 仅用于 `/workshop/`，有效期 8 小时。保管好整个数据目录，包括管理员凭据、会话密钥和发布记录。

每份投稿上限 16 MiB，插件和主题各最多 50 份待审核。上传、预览和管理请求使用 `X-Workshop-Request: 1`，浏览器来源必须和本站一致。所有新投稿须审核通过才公开。审核插件时检查同名版本、钩子、MCP 配置和代码来源。工坊不会执行插件。下架后重启不会重新公开。旧站独立运行，新增投稿和审核结果不跨站同步。

## 构建与验证

需要 .NET 10 SDK 和 Python 3。使用一个全新的输出目录，位于源码树之外。以下命令从此目录运行，路径变量分别指向内置主题目录、旧工坊的主题记录目录、插件记录目录和本次发布目录。

```powershell
dotnet restore --locked-mode
dotnet publish --no-restore -c Release -o $publish
python stage_catalogs.py --builtins $builtins --themes $themes --plugins $plugins --publish $publish
python ./tests/verify.py --publish $publish
```

首次迁移仅从 `approved` 记录复制经过大小和 SHA-256 校验的 ZIP。内置主题只复制两份目录及引用的资源。不要复制整个旧站、私有配置、历史反馈或管理员目录。后续部署可复用已验证的内置目录和种子包。运行数据与版本目录分开保留。测试使用临时目录和随机回环端口，验证包摘要、审核、上传、隐私、体积和速率限制。

## 部署与回退

1. 在 Linux 上保留 ASP.NET Core 10 运行时。把验证过的发布目录放在 `/opt/acecode-remote/releases/<version>`，只允许 root 修改。保留上一版本路径，将 `/opt/acecode-remote/current` 链接到新版本。
2. 安装 [systemd 单元](deploy/acecode-remote.service)，执行 `systemctl daemon-reload`，首次使用 `systemctl enable --now acecode-remote`，升级用 `systemctl restart acecode-remote`。确认 `python3 ./tests/verify.py --public http://127.0.0.1:17777` 通过。
3. 备份 Caddyfile，将[路由](deploy/acecode-remote.caddy)安装到 `/etc/caddy/acecode-remote.caddy`。在 `acecode.cc` 区块内加入一行 `import /etc/caddy/acecode-remote.caddy`。先执行 `caddy validate --config /etc/caddy/Caddyfile`，再执行 `systemctl reload caddy`。
4. 执行 `python3 ./tests/verify.py --public https://acecode.cc` 只读检查公开资源。使用合成反馈包检查 201 回执、私有文件摘要和公开读取拒绝。核对首页、升级清单及版本包跳转。
5. 回退时撤回本次新增的路由并重新校验、热加载，恢复上一个服务链接并重启。首次部署可停用新增单元。保留私有目录和其他服务的配置。
