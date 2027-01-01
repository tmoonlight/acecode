# ACECode 云端实例开发环境

每个 Compose 项目运行一份 Linux ACECode daemon，适合开发登录后的个人实例分配流程。当前镜像使用官方 Linux 发行包 1.0.63。这个版本还不含手机模块，要让 iPhone 连接，使用下面「用手机连接」一节的镜像。账号网关和公网中继尚未包含。

## 在这台 Mac 上运行

终端进入本目录。Docker CLI、Compose、Buildx 与 Lima 均安装在当前 macOS 用户目录。使用独立的 `acecode` 上下文，不修改默认 Docker 上下文。虚拟机运行时可以直接使用下面的命令。

```sh
export PATH="$HOME/.local/bin:$PATH"
docker --context acecode compose -p acecode-dev ps
docker --context acecode compose -p acecode-dev exec runtime bash
```

Mac 重启后，先启动 Lima，再启动原来的实例。Compose 会复用已有数据卷。

```sh
limactl start acecode
docker --context acecode compose -p acecode-dev up -d --wait
```

暂停实例可用 `docker --context acecode compose -p acecode-dev stop`。停止专用虚拟机可用 `limactl stop acecode`。不要在需要保留数据时使用 `down -v`。

## 在浏览器里打开

在 Mac 上双击 `open-web.command`。它会启动虚拟机和实例，打开网页入口，把 `/workspace` 登记成工作区，再用默认浏览器打开页面。访问口令在容器每次重启后都会变，所以每次都从这个脚本进入。

端口写在 `compose.web.yaml`，默认是本机的 12400，只绑回环地址。可用 `ACE_WEB_PORT` 换端口，用 `ACE_PROJECT` 换实例。手动执行 `up` 时要同时带上两个文件，否则容器会按不带端口的配置重建。

```sh
docker --context acecode compose -p acecode-dev -f compose.yaml -f compose.web.yaml up -d --wait
```

首次使用在“设置 > 模型”里新增模型。网页版模型页没有账号登录入口，需要填写 API 密钥。程序目录是只读的，页面上的“新版本”按钮无法完成升级，升级请更换镜像版本。

## 用手机连接

在 Mac 上双击 `connect-phone.command`。它会启动实例和中继，弹出二维码。用 iPhone 上的 ACECode 点「扫码连接」扫一下，手机顶部就会出现“云电脑”。二维码三分钟内有效，只能用一次。以后手机会自动重连，不用再扫。

中继地址写在 `cloud.env`，第一次运行时自动生成。

| 设置 | 说明 |
| --- | --- |
| `ACE_RELAY=local` | 在本机另起一个中继容器，监听 8765，手机要和 Mac 在同一个局域网 |
| `ACE_RELAY=wss://…/mobile/v1` | 使用正式中继，同时把 `ACE_RELAY_ACCESS` 换成服务端发放的密钥 |

改完地址后重新运行脚本并再扫一次码。实例的身份和已授权的手机都会保留。手机和实例之间端到端加密，中继只转发密文。本地中继没有 TLS，只在自己的局域网里使用。

这个镜像要用自己编译的包。把 `acecode` 和 `acecode-mobile` 的源码放到一台 ARM64 或 AMD64 的 Linux 上，运行 `build-phone-package.sh`，把生成的 `acecode-phone-linux-*.tar.gz` 放进 `artifacts/`。换包后先执行一次 `docker compose … build`，再运行脚本。

撤销手机：在手机的「我的 > 设备」里移除，或在实例里运行 `ace-mobile-admin list` 和 `ace-mobile-admin revoke <设备公钥>`。

整链路测试在 `acecode-mobile/tests/integration/cloud.sh`，使用独立的 Compose 项目和假模型，不影响 `acecode-dev`。

## 在 Linux 上创建实例

需要带 Compose 和 BuildKit 的 Docker 引擎。支持 Linux ARM64、AMD64。进入本目录并选择唯一的实例标识。示例中的 `acecode-dev` 是开发环境项目名。

```sh
docker compose -p acecode-dev up -d --build --wait
docker compose -p acecode-dev ps
docker compose -p acecode-dev exec runtime bash
```

首次构建从 ACECode 官方下载源获取发行包，核对本目录 SHA256SUMS 后只提取 CLI 和共享资源。也可以把同一版本的 `acecode-linux-arm64.tar.gz` 或 `acecode-linux-x64.tar.gz` 放到 artifacts 目录，构建仍强制校验。更换发行版时同步更新 Dockerfile 版本、Compose 镜像标签和校验值。

容器内可以运行 `acecode`，在独立环境中配置模型。默认没有开发机的模型密钥、Git 凭据、私有仓库或会话。不要把个人配置打入镜像。

| 位置 | 用途 |
| --- | --- |
| /workspace | 当前用户的工作区，独立持久卷 |
| /home/acecode | 配置和会话，独立持久卷 |
| /run/acecode | 运行令牌和进程元数据，临时文件系统 |
| 127.0.0.1:12399 | 仅容器内监听，启用本地令牌校验 |

实例使用 UID 10001，根文件系统只读，丢弃 Linux capabilities。健康检查在容器内使用运行令牌访问 /api/health。默认允许访问模型和代码托管服务所需的出站网络。没有自动配置公网入口、租户网络策略和生产备份。

## 手机接入边界

1. 手机的执行位置里，云电脑与自己的电脑并列，现在都靠扫码添加。接入账号后，云端改由服务端验证账号，从账号映射到不可猜测的实例标识，选取独立 Compose 项目。禁止客户端指定容器名或任意项目路径。
2. 仅受信任的控制服务负责启动、暂停、回收实例。网关和运行用户都不应挂载 Docker socket。Compose 项目隔离数据卷，面向多租户上线前仍需独立的网络和执行隔离。
3. 手机模块运行在实例的 daemon 内，主动连接中继，不对外监听。运行令牌留在实例内。中继的登记密钥目前由所有实例共用，且实例内的程序能读到它，面向多用户前要改成每个实例一份、由账号网关颁发短期凭据。
4. 登录过期或退出时停止对手机投递，并保留实例中正在运行的任务。重新登录后从会话游标恢复，避免重复派发。以上接入步骤属于后续开发。
