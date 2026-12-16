## Decisions

1. **按钮是顶层专有字段,不是 `userConfig` 的一种 type。** 旧版把不认识的 type 当字符串,
   `type: "action"` 会画成文本框并存值;顶层未知字段在旧版里只是被忽略。字段只在
   `.acecode-plugin/plugin.json` 生效,与 `effects` / `displayName` 同等待遇。每个动作 `id`
   (`^[a-z][a-z0-9-]{0,31}$`)、`title`、`kind`,最多 8 个;`hidden: true` 的不画按钮,只给插件页面调用。
   写错的动作整条跳过,原因进兼容性报告「需要作者修改」。
2. **`command` 是新的运行第三方程序的入口,规矩同钩子。** 定义(命令、Windows 命令、参数、是否常驻)
   取 SHA-256 记进安装记录的 `trusted_actions`;没记过或定义变了,接口回 409 和实际命令行,
   页面确认后带 `trust: true` 重发。检查在服务端,模型侧没有任何工具能触发或信任它。
   命令用 argv 启动(`.cmd` / `.bat` 经 `cmd.exe /d /c`),子进程只继承标准流。
3. **一次性与常驻两种运行方式,协议相同。** 标准输入一行 JSON(`action`、`args`)后关闭;
   标准输出每行一个 JSON 事件:`set_options` / `open_url` / `notify` / `result`,其它行忽略;
   标准错误丢弃。一次性默认 60 秒超时(1 秒到 10 分钟);常驻(`resident: true`)不限时,
   同一个动作只留一个实例,再点先结束旧的,daemon 退出、插件停用或卸载时结束。
   有 `result` 事件时以它的 `ok` 为准,否则看退出码。运行不持有 `plugins_mu`。
   事件经本机 WebSocket 推 `plugin_action`(带页面生成的 `runId`),只有发起的页面处理打开网址与提示。
4. **敏感值单独存放,不进 `LoadedPlugin::options`。** `options` 流向报告、技能 / 命令正文替换、
   通道卡片名称等多处;敏感值放在单独的 `secret_options`,只有子进程环境变量和 MCP 配置的
   `env` / `headers` 显式取它;钩子命令、MCP 命令与参数会出现在进程列表和连接日志里,不替换。
   漏改一处的后果是拿不到值,而不是泄漏。
5. **凭据库在 base 层,条目名用安装记录里的随机标识。** TUI 与 headless 的钩子也要拿到值,
   不能放在 apps 层。条目名 `ACECode/plugin-option/<store_id>/<插件>/<键>`,`store_id` 第一次写敏感值时
   随机生成、存在 `installed.json` 顶层:数据目录迁移后照样找得到,两个数据目录互不覆盖。
   Windows 凭据的值最多 2560 字节,敏感选项限 2048 字节。没有系统凭据库的平台写
   `<数据目录>/plugins/secrets.json`(权限 0600)。测试经 `ScopedPluginSecretBackend` 换成内存实现。
6. **只有值真的变了才算变化。** 写选项先与旧值比较(敏感值与凭据库里的比较),没有变化就不写记录、
   不加 revision、不广播、不重启;否则连接程序启动时回填会触发重启、再回填,循环下去。
   敏感值变化同样加 revision,安装记录的修改时间随之变化,其它进程的插件快照照常刷新。
7. **广播只有一个出口。** 改选项的路有设置页、命令行、另一个 daemon、连接程序与插件程序,前两条之外都不
   经过本 daemon 的接口,所以由每秒核对一次安装记录的后台线程发 `plugin_options_changed`
   (修改时间与大小没变时不读文件)。载荷带变化的键、revision 与整份选项(敏感项只有 `hasValue`)。
8. **回填不重启落在通道清单的比较上。** `liveOptions` 列出的选项不进参与比较的环境变量,
   单独放在可变的共享值里,启动连接程序时合并;值变了且连接程序在运行,发 `configure` 带
   `options`。旧插件不认这个字段,照旧收 `settings`。
9. **交还选项只能写本插件声明过的键,走同一个校验与写入函数。** 连接程序的 `set_options` 事件、
   `command` 程序的 `set_options` 事件、`connector` 动作结果里的 `options`、插件页面的 `setOptions`
   都进同一个函数;载荷与日志里不带敏感值。
10. **插件页面照特效页的隔离做法。** 页面以纯文本返回,放进只有 `allow-scripts` 的 srcdoc 框,
    第一个元素注入禁一切网络的 CSP;daemon 本来就拒绝来源不是本机的写请求。宿主转交接口按 iframe
    实例绑定插件名并核对 `event.source`;敏感值只写不读;`openExternal` 只收 http/https,清单
    `externalOrigins` 之外的地址先请用户确认;`invoke` 只收本插件声明的动作,未信任的由父页面确认;
    Esc 由注入脚本转给父页面。注入脚本不写中文字面量。meta CSP 只管 srcdoc 这份文档,页面自己跳到
    别的网址后就能联网而 `contentWindow` 不变,所以 iframe 第二次 `load` 即作废桥接、停止页面。
11. **停止 / 超时结束整棵进程树,正常结束不株连。** 经 `.cmd` 启动的程序、常驻服务拉起的子进程要一起结束,
    否则孤儿进程占着端口;`PipedProcess` 的 `kill_process_tree`(Windows 关闭即杀的 Job、POSIX 进程组)。
    程序自己正常结束时先解除株连,它打开的浏览器等不受影响。

## Not Done

- 外部浏览器页面凭短期 token 回写选项(改由插件程序的标准输出交还)。
- 插件自定义说明区(说明放进插件自己的页面)。
- 按工作区设置插件选项(选项仍只有全局一份)。
- macOS / Linux 的凭据库代码本机无法编译,靠 CI 与专门流水线验证。
