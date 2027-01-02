# 在没有界面的电脑上用手机扫码

适合只有终端的机器，例如 Linux 服务器、通过 SSH 登录的电脑。扫一次码，手机就能在这台电脑上派任务、看进度、批准操作，和连接桌面版一样。

## 准备

- **电脑**：1.0.72 或更新的正式版，支持 Linux、macOS 和 Windows。运行 `acecode daemon --help`，列表里有 `pair` 就可以用。
- **手机**：安卓 0.4.0 或 iPhone 0.1.0 第 14 版，以及更新的版本。
- **账号**：一个 ACECode 账号。电脑必须登录，手机不用。
- **网络**：电脑能访问外网。手机在家或在外都可以，电脑不用开放端口。

## 开启

1. 进入要让手机操作的项目文件夹，显示二维码。

   ```sh
   cd ~/my-project
   acecode daemon pair
   ```

   后台没有运行时会自动启动。只用手机扫码无需开放 Web 端口。

   如果还要从局域网访问 Web，可用 `acecode daemon pair --bind=192.168.1.20 --port=12399`，把示例 IP 换成本机网卡地址。已有后台的监听地址必须与 `--bind` 一致，省略该参数可直接复用。该参数只控制 Web 监听，不改变手机中继或手机直连的地址。

2. 第一次会先要求登录。在任意一台设备的浏览器里打开终端显示的网址，登录并授权，再把页面上的授权码粘贴回终端。以后不用再登录。

   这和桌面版是同一个登录，账号里的模型直接可用，对话和生图使用账号余额。想用自己的模型，运行 `acecode configure` 添加。

3. 在手机上打开 ACECode，点「扫描配对码」，对准终端里的二维码。

终端显示「已配对」（英文系统显示 Paired）就完成了。可以关掉终端，后台会继续运行。

二维码三分钟换一次，只能用一次。按 Ctrl+C 取消，这张码当场作废。

## 之后的管理

| 要做的事 | 指令 |
| --- | --- |
| 再配对一台手机 | `acecode daemon pair` |
| 查看已配对的手机 | `acecode daemon phones` |
| 让手机看到另一个项目 | `acecode daemon phones add <文件夹>` |
| 撤销一台手机 | `acecode daemon phones remove <编号>` |
| 断开所有手机 | `acecode daemon phones off` |
| 恢复连接，不用重扫 | `acecode daemon phones on` |
| 登录，或查看登录的是谁 | `acecode login` |
| 退出登录，手机马上断开，账号的模型也不能再用 | `acecode logout` |
| 查看后台是否在运行 | `acecode daemon status` |
| 停止后台 | `acecode daemon stop` |

配对过的手机能在这台电脑上执行命令，手机丢了请马上撤销。

## 开机自动运行

电脑重启后，后台不会自己启动。Linux 上把下面的内容存成 `~/.config/systemd/user/acecode.service`，路径换成 `which acecode` 显示的那个：

```ini
[Unit]
Description=ACECode daemon

[Service]
ExecStart=/usr/local/bin/acecode daemon --foreground --cwd=%h
Restart=on-failure

[Install]
WantedBy=default.target
```

然后运行：

```sh
acecode daemon stop
systemctl --user enable --now acecode
loginctl enable-linger "$USER"
```

最后一条让后台在没人登录时也运行。已配对的手机会自动连回来。macOS 的写法见 [daemon-api.md](daemon-api.md)「Starting the daemon」。

## 遇到问题

| 终端提示（中文或英文） | 处理 |
| --- | --- |
| 连不上手机中继<br>The phone relay cannot be reached | 检查电脑能否访问外网。连接中继不走代理，只能靠代理上网的电脑暂时不能用 |
| 后台是用 --yolo 启动的<br>The daemon runs with --yolo | 运行 `acecode daemon stop`，再运行 `acecode daemon pair` |
| 正在运行的后台不支持手机连接<br>The running daemon knows no phones | 后台是旧版本启动的，处理方法同上 |
| 后台是以 Windows 服务运行的<br>The daemon runs as a Windows service | 服务方式还不支持。停掉服务，再运行 `acecode daemon pair` |
| 请先登录 ACECode 账号<br>Sign in to ACECode first | 运行 `acecode login` |
| 这台电脑上另一个 ACECode 正连着手机<br>Another ACECode on this computer is connected to phones | 一台电脑同时只有一个 ACECode 接手机。关掉用另一个数据目录运行的那个，再运行一次 |
| 授权码不对或已过期<br>This code is wrong or too old | 授权码十分钟内有效、只能用一次。用终端里新显示的网址重新授权 |
| 此账号的手机连接已被停用<br>Phone access of this account is suspended | 被管理员停用，到提示的时间自动恢复，没有时间的要联系管理员 |
| 二维码只能显示在终端里<br>The code can only be shown in a terminal | 直接在终端里运行，不要接管道或写进文件。Docker 里加 `-it` |

- **二维码显示不完整或扫不出来**：把终端放大到至少 60 列、30 行，再运行一次。窗口小于这个尺寸时二维码会缩小一半，有些字体下不好扫。
- **手机上没有项目**：在项目文件夹里运行 `acecode daemon phones add`。
- **没有可选的模型**：运行 `acecode login`，看有没有登录、账号里有几个模型。1.0.72 的登录只能连手机，升级后要重新登录一次。
- **指令找不到后台**：用启动后台的同一个系统账户运行，不要一个用 `sudo`、一个不用。
- **同一台电脑也开着桌面版**：手机会连到桌面版，桌面版关掉后自动换回来。
