## 1. 协议与传输层

- [x] 1.1 `Capabilities` 富消息字段、`Inbound::card_action`、`Transport` 新虚函数(默认等同纯文字)
- [x] 1.2 插件传输层:`host_features`、能力解析、`set_commands`、`send_card` / `update_card`、流式通知、定稿
- [x] 1.3 出站队列:同一条流的片段合并、按间隔节流、不计入发送统计

## 2. 投影

- [x] 2.1 流式草稿、定稿、作废(损坏重发 / 替换 / 结束 / 转后台)
- [x] 2.2 权限、提问(每题一张)、下一步、出错提示卡片;状态变化 `update_card`;卡片簿与有效性核对

## 3. 会话路由与命令

- [x] 3.1 命令表唯一化:`/help` 文字、菜单卡片、`set_commands`
- [x] 3.2 /help、/sessions、@ref、/skills、/model、/mode、/effort、/status、分页的卡片
- [x] 3.3 `card_action` 失效拦截

## 4. 名称与说明

- [x] 4.1 清单 `description` / `labelOption` / `descriptionOption`,扫描时套用插件选项;快照与设置页

## 5. 演示与文档

- [x] 5.1 `scripts/channel_lab/` 重做(插件包 + 演示 IM + SSE 网页 + 自测)
- [x] 5.2 `docs/channel-platform-plugin.md`「Rich messages」、`docs/plugins.md`、`docs/channels.md`

## 6. 验证

- [x] 6.1 单测:卡片 / 流式 / 队列 / 传输层 / 清单 / 路由;端到端:假插件按下权限卡片、流式定稿、选项改名
- [x] 6.2 真实 daemon + 演示 IM 走一遍(见 verification.md)
