## 1. 第一期:按钮、敏感选项、变更广播、回填不重启

- [x] 1.1 说明文件解析 `settingsActions`(url / connector / command),兼容性报告列出写错的动作
- [x] 1.2 base 层插件凭据库(Windows / macOS / 文件回退)与测试用内存实现
- [x] 1.3 安装记录:`secret_keys`、`options_revision`、`trusted_actions`、`store_id`;统一的选项写入函数
- [x] 1.4 插件快照:`secret_options` 只进子进程环境变量、钩子执行与 MCP 配置
- [x] 1.5 安装 / 升级搬走明文、保留信任与 revision;卸载删凭据条目
- [x] 1.6 报告、命令行、TUI:敏感项只回是否已填
- [x] 1.7 子进程退出码;`command` 动作运行器(一次性 / 常驻、事件、信任、结束)
- [x] 1.8 插件路由:改选项、运行 / 停止动作;选项变更核对线程与 `plugin_options_changed`
- [x] 1.9 通道:`liveOptions`、`configure.options`、`set_options` 事件、`host_features.plugin_options`
- [x] 1.10 前端:动作按钮、信任确认、敏感输入、就地更新且不覆盖正在输入的字段
- [x] 1.11 单测与前端测试;泄漏检查(特征字符串不出现在数据目录、日志、接口与广播里)

## 2. 第二期:插件网页配置页

- [ ] 2.1 `page` 动作解析与页面接口(纯文本、1 MiB 上限)
- [ ] 2.2 隔离框与宿主转交接口(getOptions / setOptions / onOptionsChanged / notify / openExternal / close / invoke)
- [ ] 2.3 关闭后高亮改过的选项
- [ ] 2.4 前端测试与真浏览器验证

## 3. 文档与示例

- [ ] 3.1 `docs/plugins.md`、`docs/channel-platform-plugin.md`、`docs/daemon-api.md`
- [ ] 3.2 接入方指南(中文,不出现客户名)
- [ ] 3.3 `scripts/channel_lab` 示例插件加上按钮、页面与交还选项
- [x] 3.4 内置技能 plugin-creator 的说明文件参考
